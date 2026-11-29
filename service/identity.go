package service

import (
	"context"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"strings"
	"sync"
	"time"
)

type IdentityConfig struct {
	Roles                               RoleIDs
	AccessTTL, RefreshTTL, ChallengeTTL time.Duration
	SessionCap                          int
	Clock                               Clock
	Admission                           *Admission
	HWIDHMACKey                         []byte
}
type IdentityService struct {
	Repo     Repository
	Discord  DiscordClient
	Config   IdentityConfig
	initOnce sync.Once
	initErr  error
}

func (s *IdentityService) now() time.Time {
	if s.Config.Clock != nil {
		return s.Config.Clock.Now()
	}
	return time.Now()
}
func (s *IdentityService) defaults() error {
	if s == nil {
		return ErrUnavailable
	}
	s.initOnce.Do(func() {
		if s.Repo == nil || s.Discord == nil {
			s.initErr = ErrUnavailable
			return
		}
		if s.Config.AccessTTL <= 0 {
			s.Config.AccessTTL = 5 * time.Minute
		}
		if s.Config.RefreshTTL <= 0 {
			s.Config.RefreshTTL = 30 * 24 * time.Hour
		}
		if s.Config.ChallengeTTL <= 0 {
			s.Config.ChallengeTTL = 2 * time.Minute
		}
		if s.Config.SessionCap <= 0 {
			s.Config.SessionCap = 3
		}
		if s.Config.Roles.Customer == "" || s.Config.Roles.BetaTester == "" || s.Config.Roles.Developer == "" || s.Config.Roles.Admin == "" {
			s.initErr = ErrInvalid
		}
		if len(s.Config.HWIDHMACKey) != 0 && len(s.Config.HWIDHMACKey) < 32 {
			s.initErr = ErrInvalid
		}
	})
	return s.initErr
}
func (s *IdentityService) IssueChallenge(ctx context.Context) (Challenge, error) {
	if err := s.defaults(); err != nil {
		return Challenge{}, err
	}
	id := make([]byte, 16)
	nonce := make([]byte, 32)
	state := make([]byte, 32)
	if _, e := rand.Read(id); e != nil {
		return Challenge{}, ErrUnavailable
	}
	if _, e := rand.Read(nonce); e != nil {
		return Challenge{}, ErrUnavailable
	}
	if _, e := rand.Read(state); e != nil {
		return Challenge{}, ErrUnavailable
	}
	c := Challenge{ID: base64.RawURLEncoding.EncodeToString(id), Nonce: nonce, State: base64.RawURLEncoding.EncodeToString(state), ExpiresAt: s.now().Add(s.Config.ChallengeTTL)}
	return c, s.Repo.CreateChallenge(ctx, c)
}

type LoginRequest struct {
	Code, Verifier, ChallengeID, State, PublicKey, Proof, HWIDSignal, Source string
	Remember                                                                 bool
}

func (s *IdentityService) Login(ctx context.Context, in LoginRequest) (AuthResult, error) {
	if err := s.defaults(); err != nil {
		return AuthResult{}, err
	}
	if len(in.Code) == 0 || len(in.Code) > 2048 || len(in.Verifier) < 43 || len(in.Verifier) > 128 || len(in.HWIDSignal) > 256 {
		return AuthResult{}, ErrInvalid
	}
	pub, e := base64.RawURLEncoding.Strict().DecodeString(in.PublicKey)
	if e != nil || len(pub) != ed25519.PublicKeySize {
		return AuthResult{}, ErrInvalid
	}
	proof, e := base64.RawURLEncoding.Strict().DecodeString(in.Proof)
	if e != nil || len(proof) != ed25519.SignatureSize {
		return AuthResult{}, ErrInvalid
	}
	challenge, e := s.Repo.ConsumeChallenge(ctx, in.ChallengeID, s.now())
	if e != nil {
		return AuthResult{}, ErrUnauth
	}
	if challenge.State == "" || challenge.State != in.State || !ed25519.Verify(ed25519.PublicKey(pub), challenge.Nonce, proof) {
		return AuthResult{}, ErrUnauth
	}
	identity, e := s.Discord.ExchangeAuthorizationCode(ctx, in.Code, in.Verifier)
	if e != nil || identity.UserID == "" {
		return AuthResult{}, ErrUnauth
	}
	if s.Config.Admission != nil {
		source := in.Source
		if source == "" {
			source = "unknown"
		}
		res, ok := s.Config.Admission.Reserve(identity.UserID, identity.UserID, source)
		if !ok {
			return AuthResult{}, ErrCapacity
		}
		res.Start()
	}
	membership, e := s.Discord.Membership(ctx, identity.UserID)
	if e != nil {
		return AuthResult{}, ErrUnavailable
	}
	channels := s.Config.Roles.Channels(membership.RoleIDs)
	outcome := "allowed"
	if !membership.InGuild || len(channels) == 0 {
		outcome = "denied"
	}
	_ = s.Repo.AuditEvent(ctx, identity.UserID, "discord.entitlement_check", outcome, strings.Join(channelNames(channels), ","))
	if !membership.InGuild || len(channels) == 0 {
		_ = s.Repo.AuditEvent(ctx, identity.UserID, "discord.login_denied", "denied", "guild_or_role")
		return AuthResult{}, ErrForbidden
	}
	account, e := s.Repo.AccountByDiscord(ctx, identity.UserID)
	if errors.Is(e, ErrNotFound) {
		account, e = s.Repo.CreateAccount(ctx, identity.UserID)
		if e == nil {
			_ = s.Repo.AuditEvent(ctx, identity.UserID, "account.created", "success", "discord_oauth")
		}
	}
	if e != nil {
		return AuthResult{}, ErrUnavailable
	}
	if account.Disabled {
		return AuthResult{}, ErrForbidden
	}
	device, e := s.Repo.DeviceByAccount(ctx, account.ID)
	if errors.Is(e, ErrNotFound) {
		hwid := ""
		if in.HWIDSignal != "" {
			if len(s.Config.HWIDHMACKey) < 32 {
				return AuthResult{}, ErrUnavailable
			}
			h := hmac.New(sha256.New, s.Config.HWIDHMACKey)
			_, _ = h.Write([]byte(in.HWIDSignal))
			hwid = hex.EncodeToString(h.Sum(nil))
		}
		device = Device{ID: deviceID(pub), AccountID: account.ID, PublicKey: append([]byte(nil), pub...), HWIDSignal: hwid, RegisteredAt: s.now()}
		if e = s.Repo.RegisterDevice(ctx, device); e != nil {
			return AuthResult{}, ErrConflict
		}
	} else if e != nil {
		return AuthResult{}, ErrUnavailable
	} else if in.HWIDSignal != "" {
		if len(s.Config.HWIDHMACKey) < 32 {
			return AuthResult{}, ErrUnavailable
		}
		h := hmac.New(sha256.New, s.Config.HWIDHMACKey)
		_, _ = h.Write([]byte(in.HWIDSignal))
		signal := hex.EncodeToString(h.Sum(nil))
		if signal != device.HWIDSignal {
			if !device.HWIDResetPending || device.HWIDSignal != "" {
				return AuthResult{}, ErrForbidden
			}
			if e = s.Repo.BindHWID(ctx, account.ID, signal); e != nil {
				return AuthResult{}, ErrConflict
			}
			device.HWIDSignal = signal
			device.HWIDResetPending = false
		}
	}
	if device.Revoked || !ed25519.PublicKey(device.PublicKey).Equal(ed25519.PublicKey(pub)) {
		return AuthResult{}, ErrForbidden
	}
	return s.issue(ctx, account, device, channels, in.Remember, nil, 0)
}
func (s *IdentityService) RefreshSession(ctx context.Context, token, challengeID, state, proofText string) (AuthResult, error) {
	if err := s.defaults(); err != nil {
		return AuthResult{}, err
	}
	raw, e := base64.RawURLEncoding.Strict().DecodeString(token)
	if e != nil || len(raw) != 32 {
		return AuthResult{}, ErrUnauth
	}
	digest := sha256.Sum256(raw)
	refresh, account, device, e := s.Repo.Refresh(ctx, digest[:])
	if e != nil || refresh.Revoked || !refresh.ExpiresAt.After(s.now()) || device.Revoked || account.Disabled {
		return AuthResult{}, ErrUnauth
	}
	challenge, e := s.Repo.ConsumeChallenge(ctx, challengeID, s.now())
	if e != nil || challenge.State != state {
		return AuthResult{}, ErrUnauth
	}
	proof, e := base64.RawURLEncoding.Strict().DecodeString(proofText)
	if e != nil || !ed25519.Verify(ed25519.PublicKey(device.PublicKey), challenge.Nonce, proof) {
		return AuthResult{}, ErrUnauth
	}
	membership, e := s.Discord.Membership(ctx, account.DiscordID)
	if e != nil {
		return AuthResult{}, ErrUnavailable
	}
	channels := s.Config.Roles.Channels(membership.RoleIDs)
	_ = s.Repo.AuditEvent(ctx, account.DiscordID, "discord.entitlement_check", "refresh", strings.Join(channelNames(channels), ","))
	if !membership.InGuild || len(channels) == 0 {
		return AuthResult{}, ErrForbidden
	}
	return s.issue(ctx, account, device, channels, true, digest[:], refresh.Generation)
}
func (s *IdentityService) issue(ctx context.Context, a Account, d Device, channels []Channel, remember bool, oldRefresh []byte, generation int64) (AuthResult, error) {
	access, e := randomToken()
	if e != nil {
		return AuthResult{}, ErrUnavailable
	}
	accessDigest := sha256.Sum256(access)
	expires := s.now().Add(s.Config.AccessTTL)
	sess := Session{Digest: accessDigest[:], AccountID: a.ID, DeviceID: d.ID, Epoch: a.Epoch, ExpiresAt: expires}
	var refreshRaw []byte
	var ref *Refresh
	if remember {
		refreshRaw, e = randomToken()
		if e != nil {
			return AuthResult{}, ErrUnavailable
		}
		rd := sha256.Sum256(refreshRaw)
		if generation == 0 {
			generation = 1
		} else {
			generation++
		}
		ref = &Refresh{Digest: rd[:], AccountID: a.ID, DeviceID: d.ID, ExpiresAt: s.now().Add(s.Config.RefreshTTL), Generation: generation}
	}
	if e = s.Repo.Issue(ctx, sess, ref, oldRefresh, s.Config.SessionCap); e != nil {
		return AuthResult{}, e
	}
	return AuthResult{AccessToken: base64.RawURLEncoding.EncodeToString(access), RefreshToken: base64.RawURLEncoding.EncodeToString(refreshRaw), Account: a.DiscordID, Device: d.ID, Entitlements: channels, ExpiresAt: expires}, nil
}
func (s *IdentityService) Authorize(ctx context.Context, token string, channel *Channel) (Account, Device, []Channel, error) {
	raw, e := base64.RawURLEncoding.Strict().DecodeString(token)
	if e != nil || len(raw) != 32 {
		return Account{}, Device{}, nil, ErrUnauth
	}
	digest := sha256.Sum256(raw)
	sess, a, d, e := s.Repo.Session(ctx, digest[:])
	if e != nil || sess.Revoked || !sess.ExpiresAt.After(s.now()) || a.Disabled || sess.Epoch != a.Epoch || d.Revoked {
		return Account{}, Device{}, nil, ErrUnauth
	}
	m, e := s.Discord.Membership(ctx, a.DiscordID)
	if e != nil {
		return Account{}, Device{}, nil, ErrUnavailable
	}
	channels := s.Config.Roles.Channels(m.RoleIDs)
	outcome := "allowed"
	if !m.InGuild || len(channels) == 0 {
		outcome = "denied"
	}
	_ = s.Repo.AuditEvent(ctx, a.DiscordID, "discord.entitlement_check", outcome, strings.Join(channelNames(channels), ","))
	if !m.InGuild || len(channels) == 0 {
		_ = s.Repo.AuditEvent(ctx, a.DiscordID, "discord.authorization_denied", "denied", "membership_or_role")
		return Account{}, Device{}, nil, ErrForbidden
	}
	if channel != nil && !hasChannel(channels, *channel) {
		_ = s.Repo.AuditEvent(ctx, a.DiscordID, "release.authorization_denied", "denied", string(*channel))
		return Account{}, Device{}, nil, ErrForbidden
	}
	return a, d, channels, nil
}
func deviceID(pub []byte) string   { h := sha256.Sum256(pub); return hex.EncodeToString(h[:16]) }
func randomToken() ([]byte, error) { b := make([]byte, 32); _, e := rand.Read(b); return b, e }
func hasChannel(cs []Channel, c Channel) bool {
	for _, x := range cs {
		if x == c {
			return true
		}
	}
	return false
}
func channelNames(channels []Channel) []string {
	names := make([]string, len(channels))
	for i, channel := range channels {
		names[i] = string(channel)
	}
	return names
}
func ParseChannel(s string) (Channel, bool) {
	c := Channel(strings.ToLower(s))
	return c, c == Stable || c == Beta || c == Dev
}
