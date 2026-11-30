package service

import (
	"context"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"net/http"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

const claimLifetime = 120 * time.Second

var (
	proofIdentifier = regexp.MustCompile(`^[A-Za-z0-9._:-]{1,128}$`)
	verifierFormat  = regexp.MustCompile(`^[A-Za-z0-9._~-]{43,128}$`)
	localCodeFormat = regexp.MustCompile(`^[0123456789ABCDEFGHJKMNPQRSTVWXYZ]{12}$`)
)

// DiscordClock returns qualified UTC and process-monotonic elapsed time. Both
// values must describe the same instant. A new flow starts a new clock epoch.
type DiscordClock func() (time.Time, time.Duration)

type DiscordV2 struct {
	store    DiscordRepository
	provider discordProvider
	rest     DiscordREST
	clock    DiscordClock
	epoch    string
	closed   atomic.Bool
	fenceMu  sync.Mutex
	fences   map[string]struct{}
}

// NewDiscordV2 wires the enrolled Discord profile. Nil transport and REST use
// the actual TLS transport and REST adapter. Overrides are for owned QA fixtures.
func NewDiscordV2(cfg Config, store DiscordRepository, rest DiscordREST, transport http.RoundTripper, clock DiscordClock) (*DiscordV2, error) {
	if store == nil || !validPublicOrigin(cfg.PublicURL) || cfg.DiscordRedirectURI != cfg.PublicURL+discordCallback ||
		!validDiscordID(cfg.DiscordClientID) || !validDiscordID(cfg.DiscordGuildID) || !validProviderCredential(cfg.DiscordClientSecret) ||
		!validProviderCredential(cfg.DiscordBotToken) || !proofIdentifier.MatchString(cfg.ProofIssuer) || !proofIdentifier.MatchString(cfg.ProofAudience) {
		return nil, ErrInvalid
	}
	if transport == nil {
		transport = &http.Transport{DisableKeepAlives: true}
	}
	p := discordProvider{config: cfg, http: &http.Client{Transport: discordTransport{transport}, CheckRedirect: refuseDiscordRedirect}}
	if rest == nil {
		rest = p
	}
	if clock == nil {
		anchor := time.Now()
		clock = func() (time.Time, time.Duration) {
			now := time.Now()
			return now.UTC(), now.Sub(anchor)
		}
	}
	return &DiscordV2{store: store, provider: p, rest: rest, clock: clock, epoch: requestID(), fences: make(map[string]struct{})}, nil
}

// Close fences the clock epoch and erases all its browser claims. The caller
// stops HTTP admission first and calls Close on service shutdown/clock reset.
func (f *DiscordV2) Close(ctx context.Context) error {
	f.closed.Store(true)
	return f.store.InvalidateDiscord(ctx, f.epoch)
}

func refuseDiscordRedirect(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }

func canonicalB64(s string, size int) ([]byte, bool) {
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	return b, err == nil && len(b) == size && base64.RawURLEncoding.EncodeToString(b) == s
}

func validDiscordID(s string) bool {
	n, err := strconv.ParseUint(s, 10, 64)
	return err == nil && n != 0 && strconv.FormatUint(n, 10) == s
}

type discordChallengeInput struct {
	Operation string `json:"operation"`
	Key       string `json:"devicePublicKey"`
	PKCE      string `json:"pkceChallenge"`
	Start     string `json:"browserStartCommitment"`
	Confirm   string `json:"browserConfirmCommitment"`
}

func (f *DiscordV2) challenge(ctx context.Context, in discordChallengeInput) (Challenge, error) {
	if f.closed.Load() {
		return Challenge{}, ErrUnavailable
	}
	key, keyOK := canonicalB64(in.Key, 32)
	pkce, pkceOK := canonicalB64(in.PKCE, 32)
	start, startOK := canonicalB64(in.Start, 32)
	confirm, confirmOK := canonicalB64(in.Confirm, 32)
	if in.Operation != "discord" || !keyOK || !pkceOK || !startOK || !confirmOK {
		return Challenge{}, ErrInvalid
	}
	id, err := randomToken()
	if err != nil {
		return Challenge{}, ErrUnavailable
	}
	nonce, err := randomToken()
	if err != nil {
		return Challenge{}, ErrUnavailable
	}
	state, err := randomToken()
	if err != nil {
		return Challenge{}, ErrUnavailable
	}
	utc, mono := f.clock()
	c := Challenge{ID: base64.RawURLEncoding.EncodeToString(id[:16]), Nonce: nonce, State: base64.RawURLEncoding.EncodeToString(state), ExpiresAt: utc.Add(claimLifetime).UTC().Truncate(time.Second)}
	cfg := f.provider.config
	claim := DiscordClaim{Challenge: c, Epoch: f.epoch, MonoUntil: mono + claimLifetime, Issuer: cfg.ProofIssuer, Audience: cfg.ProofAudience,
		PublicKey: [32]byte(key), PKCE: [32]byte(pkce), Start: [32]byte(start), Confirm: [32]byte(confirm)}
	if err := f.store.CreateDiscord(ctx, claim, utc, mono); err != nil {
		return Challenge{}, err
	}
	if f.closed.Load() {
		f.cleanup(c.ID)
		return Challenge{}, ErrUnavailable
	}
	// A helper that disappears must not leave a staged code resident indefinitely.
	claimID := c.ID
	time.AfterFunc(f.remaining(&claim), func() { f.cleanup(claimID) })
	return c, nil
}

func (f *DiscordV2) remaining(c *DiscordClaim) time.Duration {
	if c == nil || f.closed.Load() || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
		return 0
	}
	utc, mono := f.clock()
	return min(c.ExpiresAt.Sub(utc.UTC()), c.MonoUntil-mono)
}

func (f *DiscordV2) cleanup(id string) {
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, _ DiscordTransaction) error {
		if c != nil && c.Epoch == f.epoch {
			c.Terminate()
		}
		return nil
	})
	if err != nil {
		// An unconfirmed cleanup fences all claims in this epoch.
		f.closed.Store(true)
	}
}

// Inspect liveness at the serialization point. Expiration erases all retained
// credentials even when the client is asking only for a static page.
func (f *DiscordV2) live(c *DiscordClaim) bool {
	if f.remaining(c) > 0 {
		return true
	}
	if c != nil {
		c.Terminate()
	}
	return false
}

func (f *DiscordV2) audit(ctx context.Context, c *DiscordClaim, action, outcome, reason string) DiscordAudit {
	utc, _ := f.clock()
	digest := sha256.Sum256([]byte(c.ID))
	subject := hex.EncodeToString(digest[:16])
	actor := subject
	if c.Identity.UserID != "" {
		account := hmac.New(sha256.New, []byte(f.epoch))
		_, _ = account.Write([]byte("discord:" + c.Identity.UserID))
		actor = hex.EncodeToString(account.Sum(nil)[:16])
	}
	return DiscordAudit{At: utc.UTC(), RequestID: RequestIDFromContext(ctx), Actor: actor, Subject: subject, Action: action, Outcome: outcome, Reason: reason}
}

type discordPoll struct {
	Verifier string `json:"pkceVerifier"`
	ID       string `json:"challengeId"`
	State    string `json:"state"`
	Proof    string `json:"deviceProof"`
	Key      string `json:"devicePublicKey"`
	HWID     string `json:"hwidSignal"`
	Remember bool   `json:"remember,omitempty"`
}

func (p discordPoll) syntactic() bool {
	_, id := canonicalB64(p.ID, 16)
	_, state := canonicalB64(p.State, 32)
	_, key := canonicalB64(p.Key, 32)
	_, proof := canonicalB64(p.Proof, 64)
	return id && state && key && proof && verifierFormat.MatchString(p.Verifier) && len(p.HWID) >= 1 && len(p.HWID) <= 256
}

func (p discordPoll) verifies(c *DiscordClaim) bool {
	key, _ := canonicalB64(p.Key, 32)
	proof, _ := canonicalB64(p.Proof, 64)
	id, _ := canonicalB64(c.ID, 16)
	state, _ := canonicalB64(c.State, 32)
	pkce := sha256.Sum256([]byte(p.Verifier))
	if c.State != p.State || !hmac.Equal(c.PublicKey[:], key) || !hmac.Equal(c.PKCE[:], pkce[:]) {
		return false
	}
	var transcript []byte
	for _, field := range [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(c.Issuer), []byte(c.Audience), []byte("discord"), id, c.Nonce, state,
		[]byte(c.ExpiresAt.Format(time.RFC3339)), c.PublicKey[:], c.PKCE[:]} {
		transcript = binary.BigEndian.AppendUint16(transcript, uint16(len(field)))
		transcript = append(transcript, field...)
	}
	return ed25519.Verify(c.PublicKey[:], transcript, proof)
}

func (f *DiscordV2) fence(id string) (func(), error) {
	f.fenceMu.Lock()
	defer f.fenceMu.Unlock()
	if _, exists := f.fences[id]; exists {
		return nil, ErrUnauth
	}
	if len(f.fences) >= 16 { // Eight active plus eight waiting in the auth lane.
		return nil, ErrUnavailable
	}
	f.fences[id] = struct{}{}
	return func() {
		f.fenceMu.Lock()
		delete(f.fences, id)
		f.fenceMu.Unlock()
	}, nil
}

func (f *DiscordV2) pollWork(ctx context.Context, p discordPoll, hwid string) (DiscordClaim, error) {
	var work DiscordClaim
	var outcome error
	var expired bool
	submission := sha256.Sum256([]byte(strconv.FormatBool(p.Remember) + ":" + hwid))
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: p.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		outcome = ErrUnauth
		if c == nil {
			return nil
		}
		wasActive := c.Phase != DiscordTerminal
		if !f.live(c) {
			expired = wasActive
			return tx.Audit(f.audit(ctx, c, "discord.poll", "deny", "spent_or_expired"))
		}
		if c.Phase == DiscordExchanging || c.Phase == DiscordIssuing {
			return tx.Audit(f.audit(ctx, c, "discord.poll", "deny", "spent_or_expired"))
		}
		if !p.verifies(c) || c.Phase >= DiscordExchanging && !hmac.Equal(c.Submission[:], submission[:]) {
			return tx.Audit(f.audit(ctx, c, "discord.poll", "deny", "proof_or_binding"))
		}
		outcome = nil
		switch c.Phase {
		case DiscordAvailable:
			c.Phase, c.Submission = DiscordExchanging, submission
			work = *c
			c.Code = ""
		case DiscordApproved:
			c.Phase = DiscordIssuing
			work = *c
		}
		return nil
	})
	if err != nil {
		if expired {
			f.cleanup(p.ID)
		}
		return DiscordClaim{}, err
	}
	return work, outcome
}

func (f *DiscordV2) auditConcurrentPoll(ctx context.Context, id string) error {
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if c == nil {
			return nil
		}
		return tx.Audit(f.audit(ctx, c, "discord.poll", "deny", "concurrent_poll"))
	})
	if err != nil {
		return ErrUnavailable
	}
	return ErrUnauth
}

func (f *DiscordV2) exchange(ctx context.Context, work *DiscordClaim, verifier string) error {
	if f.remaining(work) <= 0 || ctx.Err() != nil {
		work.Code = ""
		return f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	token, err := f.provider.redeem(ctx, work.Code, verifier)
	work.Code = ""
	if err != nil {
		return f.claimFailure(ctx, work.ID, err)
	}
	if f.remaining(work) <= 0 || ctx.Err() != nil {
		return f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	identityCtx, cancel := context.WithTimeout(ctx, providerBudget)
	identity, err := f.rest.Identity(identityCtx, token)
	token = ""
	if identityCtx.Err() != nil {
		err = ErrUnavailable
	}
	cancel()
	if err != nil || !validIdentity(identity) {
		if err == nil {
			err = ErrUnauth
		}
		return f.claimFailure(ctx, work.ID, err)
	}
	decision, err := randomToken()
	if err != nil {
		return ErrUnavailable
	}
	var stored bool
	err = f.store.UpdateDiscord(ctx, DiscordSelector{ID: work.ID}, func(c *DiscordClaim, _ DiscordTransaction) error {
		if f.live(c) && c.Phase == DiscordExchanging && ctx.Err() == nil {
			c.Phase, c.Identity, c.Decision = DiscordAwaitingApproval, identity, [32]byte(decision)
			stored = true
		}
		return nil
	})
	if !stored || err != nil {
		return f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	return nil
}

func (f *DiscordV2) claimFailure(ctx context.Context, id string, cause error) error {
	ctx, cancel := context.WithTimeout(context.WithoutCancel(ctx), time.Second)
	defer cancel()
	result := error(ErrUnauth)
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if !f.live(c) {
			return nil
		}
		if errors.Is(cause, ErrUnauth) || errors.Is(cause, ErrForbidden) {
			if err := tx.Audit(f.audit(ctx, c, "discord.provider", "deny", "provider_denial")); err != nil {
				return err
			}
			result = cause
		} else {
			result = &APIError{Status: 503, Code: "not_ready", RetryAfter: 10}
		}
		c.Terminate()
		return nil
	})
	if err != nil {
		return ErrUnavailable
	}
	return result
}

func hwidDigest(key []byte, value string) string {
	h := hmac.New(sha256.New, key)
	_, _ = h.Write([]byte(value))
	return hex.EncodeToString(h.Sum(nil))
}

func (f *DiscordV2) issue(ctx context.Context, work DiscordClaim, cfg IdentityConfig, hwid string, remember bool) (AuthResult, error) {
	if f.remaining(&work) <= 0 || ctx.Err() != nil {
		return AuthResult{}, f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	memberCtx, cancel := context.WithTimeout(ctx, providerBudget)
	m, err := f.rest.Membership(memberCtx, work.Identity.UserID)
	if memberCtx.Err() != nil {
		err = ErrUnavailable
	}
	cancel()
	if err != nil {
		return AuthResult{}, f.claimFailure(ctx, work.ID, err)
	}
	channels := cfg.Roles.Channels(m.RoleIDs)
	if !m.InGuild || len(channels) == 0 {
		return AuthResult{}, f.claimFailure(ctx, work.ID, ErrForbidden)
	}
	access, err := randomToken()
	if err != nil {
		return AuthResult{}, ErrUnavailable
	}
	refresh, err := randomToken()
	if err != nil {
		return AuthResult{}, ErrUnavailable
	}
	var output AuthResult
	var outcome error = ErrUnauth
	err = f.store.UpdateDiscord(ctx, DiscordSelector{ID: work.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if !f.live(c) || c.Phase != DiscordIssuing || c.Identity != work.Identity || ctx.Err() != nil {
			return nil
		}
		utc, _ := f.clock()
		in := DiscordIssuance{At: utc.UTC(), PublicKey: c.PublicKey, HWIDDigest: hwid, AccessDigest: sha256.Sum256(access),
			Remember: remember, Cap: min(cfg.SessionCap, 3), AccessUntil: utc.Add(min(cfg.AccessTTL, 5*time.Minute)).UTC().Truncate(time.Second),
			RefreshUntil: utc.Add(min(cfg.RefreshTTL, 30*24*time.Hour)).UTC().Truncate(time.Second), RefreshDigest: sha256.Sum256(refresh),
			Live: func() bool { return f.remaining(&work) > 0 && ctx.Err() == nil }}
		audit := f.audit(ctx, c, "discord.issue", "allow", "approved")
		var device string
		device, outcome = tx.Issue(in, audit)
		if outcome != nil {
			if !errors.Is(outcome, ErrUnauth) && !errors.Is(outcome, ErrCapacity) {
				return outcome
			}
			audit.Outcome, audit.Reason = "deny", "device_or_session_policy"
			if err := tx.Audit(audit); err != nil {
				return err
			}
		} else {
			output = AuthResult{AccessToken: base64.RawURLEncoding.EncodeToString(access), Account: c.Identity.UserID,
				Device: device, Entitlements: channels, ExpiresAt: in.AccessUntil}
			if remember {
				output.RefreshToken = base64.RawURLEncoding.EncodeToString(refresh)
			}
		}
		c.Terminate()
		return nil
	})
	if err != nil {
		if errors.Is(err, ErrUnauth) {
			return AuthResult{}, ErrUnauth
		}
		if f.remaining(&work) <= 0 {
			return AuthResult{}, ErrUnauth
		}
		return AuthResult{}, ErrUnavailable
	}
	return output, outcome
}

// Detect clock jumps or explicit invalidation while a provider is in flight.
func (f *DiscordV2) workContext(parent context.Context, work DiscordClaim) (context.Context, func()) {
	cutoffs := DiscordClaim{Challenge: Challenge{ExpiresAt: work.ExpiresAt}, Epoch: work.Epoch, MonoUntil: work.MonoUntil, Phase: work.Phase}
	ctx, cancel := context.WithTimeout(parent, f.remaining(&cutoffs))
	finished := make(chan struct{})
	go func() {
		defer close(finished)
		ticker := time.NewTicker(25 * time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
				if f.remaining(&cutoffs) <= 0 {
					cancel()
					return
				}
			}
		}
	}()
	return ctx, func() { cancel(); <-finished }
}

func codeCommitment(kind, code string) [32]byte {
	return sha256.Sum256([]byte("MOTCHI-DISCORD-" + kind + "-V2:" + code))
}

// Go's JSON decoder substitutes U+FFFD for unpaired UTF-16 escapes. Reject
// those wire strings before decoding, along with duplicate keys and bad UTF-8.
func strictDiscordJSON(b []byte) bool {
	if !validJSONBytes(b) {
		return false
	}
	s := string(b)
	for i := 0; i < len(s); i++ {
		if s[i] != '\\' {
			continue
		}
		i++
		if s[i] != 'u' {
			continue
		}
		code, _ := strconv.ParseUint(s[i+1:i+5], 16, 16)
		i += 4
		if code >= 0xdc00 && code <= 0xdfff {
			return false
		}
		if code >= 0xd800 && code <= 0xdbff {
			if len(s) <= i+6 || !strings.HasPrefix(s[i+1:], `\u`) {
				return false
			}
			low, _ := strconv.ParseUint(s[i+3:i+7], 16, 16)
			if low < 0xdc00 || low > 0xdfff {
				return false
			}
			i += 6
		}
	}
	return true
}
