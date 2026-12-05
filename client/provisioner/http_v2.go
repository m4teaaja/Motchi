package provisioner

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"reflect"
	"regexp"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

const v2PendingInterval = 10 * time.Second

var (
	v2B64          = regexp.MustCompile(`^[A-Za-z0-9_-]+$`)
	v2CodeAlphabet = []byte("0123456789ABCDEFGHJKMNPQRSTVWXYZ")
)

// DeviceKey is the helper's private-key boundary. Implementations must keep
// private key bytes inside their storage provider and return only signatures.
type DeviceKey interface {
	PublicKey() ed25519.PublicKey
	Sign([]byte) ([]byte, error)
}

var ErrDeviceKeyNotFound = errors.New("device key not enrolled")

// DeviceKeyStore lets a platform implementation provide protected key storage.
// Remembered authentication calls Load only; key creation is confined to the
// interactive path so missing storage cannot silently replace device identity.
type DeviceKeyStore interface {
	Load(context.Context) (DeviceKey, error)
	Create(context.Context) (DeviceKey, error)
}

// RememberedSessionStore owns the opaque rotating refresh token. Values passed
// to methods are borrowed and must not be retained after return.
type RememberedSessionStore interface {
	Load(context.Context) ([]byte, error)
	Store(context.Context, []byte) error
	// Rotate atomically matches the current predecessor and replaces it with
	// the successor; it must not expose a gap with neither token stored.
	Rotate(context.Context, []byte, []byte) error
	Clear(context.Context) error
}

// SignInPresenter is helper-local UI. It must retain codes only in its private
// display state, never log or serialize them, and erase that state on ClearCodes.
type SignInPresenter interface {
	OpenAuthorization(context.Context, string) error
	PresentCodes(context.Context, []byte, []byte) error
	ClearCodes()
}

type HWIDSignal func(context.Context) ([]byte, error)

type HTTPV2AuthConfig struct {
	HTTP                         *HTTPClient
	Issuer, Audience             string
	DiscordClientID, RedirectURI string
	KeyStore                     DeviceKeyStore
	Remembered                   RememberedSessionStore
	Presenter                    SignInPresenter
	HWID                         HWIDSignal
	Random                       io.Reader
	Now                          func() time.Time
	// TrustedNow is installed by New from the durable S05 clock policy. It
	// returns an error when the sample or persisted floor cannot be verified.
	TrustedNow func() (time.Time, error)
}

// HTTPV2Authenticator consumes the frozen HTTP V2 contract and returns only
// the access token and current ordered startup grants to Coordinator.
type HTTPV2Authenticator struct{ cfg HTTPV2AuthConfig }

func NewHTTPV2Authenticator(cfg HTTPV2AuthConfig) (*HTTPV2Authenticator, error) {
	if cfg.HTTP == nil || cfg.HTTP.origin == nil || cfg.HTTP.origin.Scheme != "https" || cfg.KeyStore == nil ||
		!validV2Enrollment(cfg.Issuer) || !validV2Enrollment(cfg.Audience) {
		return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	if cfg.Random == nil {
		cfg.Random = rand.Reader
	}
	if cfg.Now == nil {
		cfg.Now = cfg.HTTP.now
	}
	if cfg.Remembered == nil {
		return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	cfg.HTTP.useV2 = true
	return &HTTPV2Authenticator{cfg: cfg}, nil
}

func validV2Enrollment(s string) bool {
	if len(s) < 1 || len(s) > 128 {
		return false
	}
	for _, c := range s {
		if !(c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || strings.ContainsRune("._:-", c)) {
			return false
		}
	}
	return true
}

func (a *HTTPV2Authenticator) Authenticate(ctx context.Context, credential DeviceCredential) (Session, []Channel, error) {
	if ctx == nil || len(credential) != 2 || (credential[0] != 1 && credential[0] != 2) || credential[1] > 1 || credential[0] == 2 && credential[1] != 0 {
		return nil, nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	mode, remember := credential[0], credential[1] == 1
	var key DeviceKey
	var err error
	if mode == 2 {
		key, err = a.cfg.KeyStore.Load(ctx)
	} else {
		key, err = a.cfg.KeyStore.Load(ctx)
		if errors.Is(err, ErrDeviceKeyNotFound) {
			key, err = a.cfg.KeyStore.Create(ctx)
		}
	}
	if err != nil || key == nil || len(key.PublicKey()) != ed25519.PublicKeySize {
		// A device key-store adapter failure must not become an unwrap-able
		// cause: its error can carry storage paths or provider detail.
		return nil, nil, failure(StageAuthenticate, CodeInternal, nil)
	}
	pub := append(ed25519.PublicKey(nil), key.PublicKey()...)
	defer wipe(pub)
	if mode == 1 {
		return a.interactive(ctx, key, pub, remember)
	}
	return a.refresh(ctx, key, pub)
}

func (a *HTTPV2Authenticator) expiryNow() (time.Time, error) {
	if a.cfg.TrustedNow != nil {
		now, err := a.cfg.TrustedNow()
		if err != nil || now.IsZero() {
			return time.Time{}, policy.ErrClock
		}
		return now, nil
	}
	if a.cfg.Now == nil {
		return time.Time{}, policy.ErrClock
	}
	now := a.cfg.Now()
	if now.IsZero() {
		return time.Time{}, policy.ErrClock
	}
	return now, nil
}

type v2Challenge struct {
	ID        string `json:"challengeId"`
	Nonce     string `json:"challenge"`
	State     string `json:"state"`
	ExpiresAt string `json:"expiresAt"`
}
type v2Session struct {
	Access    []byte    `json:"accessToken"`
	Refresh   []byte    `json:"refreshToken"`
	Account   string    `json:"account"`
	Device    string    `json:"device"`
	Grants    []Channel `json:"entitlements"`
	ExpiresAt string    `json:"expiresAt"`
}

// UnmarshalJSON keeps bearer material mutable so callers can erase it. The
// success wire-shape validator rejects escapes before any token is accepted.
func (s *v2Session) UnmarshalJSON(raw []byte) error {
	wipe(s.Access)
	wipe(s.Refresh)
	*s = v2Session{}
	var wire struct {
		Access    json.RawMessage `json:"accessToken"`
		Refresh   json.RawMessage `json:"refreshToken"`
		Account   string          `json:"account"`
		Device    string          `json:"device"`
		Grants    []Channel       `json:"entitlements"`
		ExpiresAt string          `json:"expiresAt"`
	}
	defer func() {
		wipe(wire.Access)
		wipe(wire.Refresh)
	}()
	if err := json.Unmarshal(raw, &wire); err != nil {
		return err
	}
	access, err := mutableJSONString(wire.Access)
	if err != nil {
		return err
	}
	var refresh []byte
	if len(wire.Refresh) != 0 && !bytes.Equal(wire.Refresh, []byte("null")) {
		refresh, err = mutableJSONString(wire.Refresh)
		if err != nil {
			wipe(access)
			return err
		}
	}
	*s = v2Session{Access: access, Refresh: refresh, Account: wire.Account, Device: wire.Device, Grants: wire.Grants, ExpiresAt: wire.ExpiresAt}
	return nil
}

func mutableJSONString(raw []byte) ([]byte, error) {
	if len(raw) < 2 || raw[0] != '"' || raw[len(raw)-1] != '"' || bytes.IndexByte(raw[1:len(raw)-1], '\\') >= 0 {
		return nil, errors.New("invalid token encoding")
	}
	return append([]byte(nil), raw[1:len(raw)-1]...), nil
}

type v2Me struct {
	Account   string    `json:"account"`
	Device    string    `json:"device"`
	Grants    []Channel `json:"entitlements"`
	ExpiresAt string    `json:"expiresAt"`
}

func (a *HTTPV2Authenticator) interactive(ctx context.Context, key DeviceKey, pub ed25519.PublicKey, remember bool) (Session, []Channel, error) {
	if a.cfg.Presenter == nil || a.cfg.HWID == nil || !validDiscordAccount(a.cfg.DiscordClientID) || !validRedirect(a.cfg.RedirectURI) {
		return nil, nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	defer a.cfg.Presenter.ClearCodes()
	verifier, err := randomVerifier(a.cfg.Random)
	if err != nil {
		return nil, nil, failure(StageAuthenticate, CodeInternal, nil)
	}
	defer wipe(verifier)
	startCode, err := randomBrowserCode(a.cfg.Random)
	if err != nil {
		return nil, nil, failure(StageAuthenticate, CodeInternal, nil)
	}
	defer wipe(startCode)
	confirmCode, err := distinctBrowserConfirmation(a.cfg.Random, startCode)
	if err != nil {
		return nil, nil, failure(StageAuthenticate, CodeInternal, nil)
	}
	defer func() { wipe(confirmCode) }()
	hwid, err := a.cfg.HWID(ctx)
	if err != nil || len(hwid) == 0 || len(hwid) > 256 {
		wipe(hwid)
		return nil, nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	defer wipe(hwid)
	pChallenge := sha256.Sum256(verifier)
	startCommit := commitment("MOTCHI-DISCORD-START-V2:", startCode)
	confirmCommit := commitment("MOTCHI-DISCORD-CONFIRM-V2:", confirmCode)
	request := map[string]string{"operation": "discord", "devicePublicKey": enc64(pub), "pkceChallenge": enc64(pChallenge[:]), "browserStartCommitment": enc64(startCommit[:]), "browserConfirmCommitment": enc64(confirmCommit[:])}
	challenge, deadline, err := a.createChallenge(ctx, request)
	if err != nil {
		return nil, nil, err
	}
	startURL := *a.cfg.HTTP.origin
	startURL.Path = "/v2/sessions/discord/start"
	startURL.RawQuery = ""
	if err = a.cfg.Presenter.PresentCodes(ctx, startCode, confirmCode); err != nil {
		return nil, nil, failure(StageAuthenticate, CodeCancelled, nil)
	}
	if err = a.cfg.Presenter.OpenAuthorization(ctx, startURL.String()); err != nil {
		return nil, nil, failure(StageAuthenticate, CodeNetwork, nil)
	}
	return a.pollDiscord(ctx, key, pub, verifier, hwid, remember, challenge, deadline)
}

func (a *HTTPV2Authenticator) refresh(ctx context.Context, key DeviceKey, pub ed25519.PublicKey) (Session, []Channel, error) {
	predecessor, err := a.cfg.Remembered.Load(ctx)
	if err != nil || len(predecessor) != 32 {
		wipe(predecessor)
		// A refresh-store adapter failure must not become an unwrap-able cause.
		return nil, nil, failure(StageAuthenticate, CodeAuthentication, nil)
	}
	defer wipe(predecessor)
	challenge, deadline, err := a.createChallenge(ctx, map[string]string{"operation": "refresh", "devicePublicKey": enc64(pub)})
	if err != nil {
		return nil, nil, err
	}
	ctx, cancel := context.WithDeadline(ctx, deadline)
	defer cancel()
	proof, err := a.proof(key, pub, "refresh", challenge, sha256.Sum256(predecessor))
	if err != nil {
		return nil, nil, failure(StageAuthenticate, CodeInternal, err)
	}
	defer wipe(proof)
	// Recheck the qualified trusted UTC and the original monotonic deadline at
	// dispatch, after signing: signing cost must not push dispatch past either
	// cutoff, and equality with a cutoff fails closed.
	expiry, err := time.Parse("2006-01-02T15:04:05Z", challenge.ExpiresAt)
	now, clockErr := a.expiryNow()
	if err != nil || clockErr != nil || !now.Before(expiry) || !time.Now().Before(deadline) {
		return nil, nil, failure(StageAuthenticate, CodeTimeout, nil)
	}
	body := map[string]string{"refreshToken": enc64(predecessor), "challengeId": challenge.ID, "state": challenge.State, "deviceProof": enc64(proof)}
	var out v2Session
	defer func() { wipe(out.Access); wipe(out.Refresh) }()
	err = a.v2Request(ctx, http.MethodPost, "/v2/sessions/refresh", nil, body, 200, &out, true)
	if err != nil {
		var f *Failure
		if errors.As(err, &f) && (f.refreshUncommitted || f.Code == CodeRateLimited) {
			return nil, nil, err
		}
		if errors.As(err, &f) && f.Code == CodeNotEntitled {
			outcome := failure(StageAuthenticate, CodeNotEntitled, nil)
			if clearErr := a.clearRemembered(ctx); clearErr != nil {
				return nil, nil, markRefreshClearPending(outcome)
			}
			return nil, nil, outcome
		}
		// Once the refresh POST may have been dispatched, every other outcome
		// can have consumed the predecessor and is treated as interactive recovery.
		outcome := failure(StageAuthenticate, CodeAuthentication, nil)
		if clearErr := a.clearRemembered(ctx); clearErr != nil {
			return nil, nil, markRefreshClearPending(outcome)
		}
		return nil, nil, outcome
	}
	result, grants, err := a.acceptSession(ctx, out, true, true, predecessor)
	if err != nil {
		var f *Failure
		if errors.As(err, &f) && f.sessionEstablished {
			// acceptSession owns the post-rotation outcome and any pending
			// successor retirement. Pass both through to the coordinator.
			return nil, nil, err
		}
		// The refresh POST already returned a 200, so the predecessor may have
		// been consumed and the successor is unknown. Clear the predecessor and
		// report the uncertain rotation as Startup 301 (fresh interactive auth),
		// never a protocol error that could preserve a spent predecessor.
		outcome := failure(StageAuthenticate, CodeAuthentication, nil)
		if clearErr := a.clearRemembered(ctx); clearErr != nil {
			return nil, nil, markRefreshClearPending(outcome)
		}
		return nil, nil, outcome
	}
	return result, grants, nil
}

func (a *HTTPV2Authenticator) createChallenge(ctx context.Context, body map[string]string) (v2Challenge, time.Time, error) {
	start := time.Now()
	var out v2Challenge
	err := a.v2Request(ctx, http.MethodPost, "/v2/device/challenges", nil, body, 201, &out, false)
	if err != nil {
		return v2Challenge{}, time.Time{}, err
	}
	if !validEncoded(out.ID, 16) || !validEncoded(out.Nonce, 32) || !validEncoded(out.State, 32) {
		return v2Challenge{}, time.Time{}, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	exp, err := time.Parse("2006-01-02T15:04:05Z", out.ExpiresAt)
	if err != nil || exp.UTC().Format("2006-01-02T15:04:05Z") != out.ExpiresAt {
		return v2Challenge{}, time.Time{}, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	deadline := start.Add(120 * time.Second)
	now, clockErr := a.expiryNow()
	if clockErr != nil {
		return v2Challenge{}, time.Time{}, failure(StageAuthenticate, CodeTimeout, clockErr)
	}
	if exp.Before(now.Add(120 * time.Second)) {
		deadline = start.Add(max(0, exp.Sub(now)))
	}
	if !time.Now().Before(deadline) {
		return v2Challenge{}, time.Time{}, failure(StageAuthenticate, CodeTimeout, nil)
	}
	return out, deadline, nil
}

func (a *HTTPV2Authenticator) pollDiscord(parent context.Context, key DeviceKey, pub ed25519.PublicKey, verifier, hwid []byte, remember bool, c v2Challenge, deadline time.Time) (Session, []Channel, error) {
	ctx, cancel := context.WithDeadline(parent, deadline)
	defer cancel()
	expiry, err := time.Parse("2006-01-02T15:04:05Z", c.ExpiresAt)
	if err != nil || expiry.UTC().Format("2006-01-02T15:04:05Z") != c.ExpiresAt {
		return nil, nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	vSum := sha256.Sum256(verifier)
	proof, err := a.proof(key, pub, "discord", c, vSum)
	if err != nil {
		return nil, nil, failure(StageAuthenticate, CodeInternal, err)
	}
	defer wipe(proof)
	body := map[string]any{"pkceVerifier": string(verifier), "challengeId": c.ID, "state": c.State, "deviceProof": enc64(proof), "devicePublicKey": enc64(pub), "hwidSignal": string(hwid), "remember": remember}
	for {
		// Recheck the qualified trusted clock at every dispatch: an advancing
		// clock must not keep polling past the challenge's signed expiry. The
		// original monotonic deadline still bounds the context above.
		now, clockErr := a.expiryNow()
		if clockErr != nil || !now.Before(expiry) {
			return nil, nil, failure(StageAuthenticate, CodeTimeout, nil)
		}
		var out v2Session
		defer func() { wipe(out.Access); wipe(out.Refresh) }()
		pending, wait, err := a.v2DiscordPoll(ctx, body, remember, &out)
		if err != nil {
			return nil, nil, err
		}
		if !pending {
			result, grants, err := a.acceptSession(ctx, out, remember, false, nil)
			if err != nil {
				return nil, nil, err
			}
			return result, grants, nil
		}
		if wait < v2PendingInterval {
			wait = v2PendingInterval
		}
		t := time.NewTimer(wait)
		select {
		case <-ctx.Done():
			t.Stop()
			return nil, nil, classify(StageAuthenticate, ctx.Err())
		case <-t.C:
		}
	}
}

func (a *HTTPV2Authenticator) v2DiscordPoll(ctx context.Context, body map[string]any, remember bool, out *v2Session) (bool, time.Duration, error) {
	raw, err := json.Marshal(body)
	if err != nil {
		return false, 0, failure(StageAuthenticate, CodeInternal, nil)
	}
	defer wipe(raw)
	status, headers, data, err := a.rawV2(ctx, http.MethodPost, "/v2/sessions/discord", nil, raw, []int{http.StatusAccepted, http.StatusCreated})
	if err != nil {
		return false, 0, err
	}
	defer wipe(data)
	if status == 202 {
		if len(data) != 0 || len(headers.Values("Content-Type")) != 0 || len(headers.Values("Location")) != 0 || !validRetryAfterValue(headers, 10, 10) {
			return false, 0, failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		return true, 10 * time.Second, nil
	}
	if status != 201 {
		return false, 0, mapV2Error(status, headers, data, true, false)
	}
	now, clockErr := a.expiryNow()
	if !hasMediaHeaders(headers, "application/json") || decodeStrict(data, out) != nil || !validSessionWireShape(data, remember) || clockErr != nil || !validV2Session(*out, now, remember) {
		return false, 0, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	return false, 0, nil
}

func (a *HTTPV2Authenticator) acceptSession(ctx context.Context, out v2Session, requireRefresh, rotated bool, predecessor []byte) (Session, []Channel, error) {
	now, clockErr := a.expiryNow()
	if clockErr != nil || !validV2Session(out, now, requireRefresh) {
		wipe(out.Access)
		wipe(out.Refresh)
		return nil, nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	defer wipe(out.Access)
	defer wipe(out.Refresh)
	access := append([]byte(nil), out.Access...)
	wipe(out.Access)
	if len(out.Refresh) != 0 {
		token, e := dec64Bytes(out.Refresh, 32)
		if e != nil {
			wipe(access)
			return nil, nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		if rotated {
			e = a.cfg.Remembered.Rotate(ctx, predecessor, token)
		} else {
			e = a.cfg.Remembered.Store(ctx, token)
		}
		wipe(token)
		if e != nil {
			a.revokeAccess(access)
			wipe(access)
			if clearErr := a.clearRemembered(ctx); clearErr != nil {
				return nil, nil, clearErr
			}
			return nil, nil, failure(StageAuthenticate, CodeInternal, nil)
		}
	} else if requireRefresh {
		wipe(access)
		return nil, nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
	} else {
		if e := a.clearRemembered(ctx); e != nil {
			a.revokeAccess(access)
			wipe(access)
			return nil, nil, e
		}
	}
	// Current grants come from /v2/me, never the exchange's own entitlements:
	// the service rechecks authorization at delivery.
	grants, err := a.meGrants(ctx, access)
	if err != nil {
		a.revokeAccess(access)
		wipe(access)
		if rotated {
			// A transient failure after rotation requires interactive Retry.
			// Classify it before attaching the successor's retirement state.
			var f *Failure
			if errors.As(err, &f) {
				switch f.Code {
				case CodeRateLimited, CodeUnavailable, CodeNetwork, CodeTimeout, CodeTruncated:
					err = failure(StageAuthenticate, CodeAuthentication, nil)
				}
			}
		}
		if clearErr := a.clearRemembered(ctx); clearErr != nil {
			err = markRefreshClearPending(err)
		}
		return nil, nil, withSessionEstablished(err)
	}
	a.cfg.HTTP.rememberCurrentGrants(access, grants)
	return Session(access), grants, nil
}

// markRefreshClearPending carries a failed refresh-store clear alongside the
// typed authentication outcome so settlement can retry the clear.
func markRefreshClearPending(err error) error {
	var f *Failure
	if errors.As(err, &f) {
		f.refreshClearPending = true
	}
	return err
}

// withSessionEstablished marks a post-rotation failure so refresh preserves its
// typed outcome instead of remapping it to the ambiguous Startup 301.
func withSessionEstablished(err error) error {
	var f *Failure
	if errors.As(err, &f) {
		f.sessionEstablished = true
	}
	return err
}

// meGrants fetches the current ordered channel grants for a live access bearer
// via GET /v2/me. The exchange response's entitlements are never authoritative.
func (a *HTTPV2Authenticator) meGrants(ctx context.Context, access []byte) ([]Channel, error) {
	var out v2Me
	if err := a.v2Request(ctx, http.MethodGet, "/v2/me", Session(access), nil, 200, &out, false); err != nil {
		return nil, err
	}
	now, clockErr := a.expiryNow()
	if clockErr != nil || !validV2Time(out.ExpiresAt, now) || !validDiscordAccount(out.Account) || !validDeviceID(out.Device) || !validChannels(out.Grants) {
		return nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	return append([]Channel(nil), out.Grants...), nil
}

func validV2Session(s v2Session, now time.Time, refresh bool) bool {
	if !validEncodedBytes(s.Access, 32) || !validDiscordAccount(s.Account) || !validDeviceID(s.Device) || s.Grants == nil || !validChannels(s.Grants) || !validV2Time(s.ExpiresAt, now) || refresh && !validEncodedBytes(s.Refresh, 32) {
		return false
	}
	if refresh {
		return validEncodedBytes(s.Refresh, 32)
	}
	return len(s.Refresh) == 0
}

// Go decoding otherwise makes absent, null, and zero-value fields
// indistinguishable. Validate the wire shape before accepting success bodies.
func validSessionWireShape(raw []byte, remember bool) bool {
	var fields map[string]json.RawMessage
	defer func() {
		for _, field := range fields {
			wipe(field)
		}
	}()
	if json.Unmarshal(raw, &fields) != nil {
		return false
	}
	var grants []json.RawMessage
	defer func() {
		for _, grant := range grants {
			wipe(grant)
		}
	}()
	grantRaw, ok := fields["entitlements"]
	if !ok || bytes.Equal(bytes.TrimSpace(grantRaw), []byte("null")) || json.Unmarshal(grantRaw, &grants) != nil {
		return false
	}
	refreshRaw, hasRefresh := fields["refreshToken"]
	if remember {
		return hasRefresh && nonEmptyJSONString(refreshRaw)
	}
	return !hasRefresh
}

func nonEmptyJSONString(raw []byte) bool {
	trimmed := bytes.TrimSpace(raw)
	return len(trimmed) > 2 && trimmed[0] == '"' && trimmed[len(trimmed)-1] == '"'
}

func validMeWireShape(raw []byte) bool {
	var fields map[string]json.RawMessage
	defer func() {
		for _, field := range fields {
			wipe(field)
		}
	}()
	if json.Unmarshal(raw, &fields) != nil {
		return false
	}
	var grants []json.RawMessage
	defer func() {
		for _, grant := range grants {
			wipe(grant)
		}
	}()
	grantRaw, ok := fields["entitlements"]
	return ok && !bytes.Equal(bytes.TrimSpace(grantRaw), []byte("null")) && json.Unmarshal(grantRaw, &grants) == nil
}

func (a *HTTPV2Authenticator) clearRemembered(_ context.Context) error {
	cleanup, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	return a.AuthenticationCommitFailed(cleanup)
}
func (a *HTTPV2Authenticator) AuthenticationCommitFailed(ctx context.Context) error {
	if err := a.cfg.Remembered.Clear(ctx); err != nil {
		return markRefreshClearPending(failure(StageAuthenticate, CodeStaging, nil))
	}
	return nil
}
func (a *HTTPV2Authenticator) revokeAccess(access []byte) {
	cleanup, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_ = a.cfg.HTTP.Revoke(cleanup, Session(access))
}
func validV2Time(v string, now time.Time) bool {
	t, e := time.Parse("2006-01-02T15:04:05Z", v)
	return e == nil && t.UTC().Format("2006-01-02T15:04:05Z") == v && !now.IsZero() && now.Before(t)
}
func validEncoded(v string, n int) bool      { b, e := dec64(v, n); wipe(b); return e == nil }
func validEncodedBytes(v []byte, n int) bool { b, e := dec64Bytes(v, n); wipe(b); return e == nil }
func validDiscordAccount(v string) bool {
	if len(v) < 1 || len(v) > 20 || v[0] == '0' {
		return false
	}
	n, e := strconv.ParseUint(v, 10, 64)
	return e == nil && n > 0 && strconv.FormatUint(n, 10) == v
}
func validDeviceID(v string) bool { return len(v) == 32 && isLowerHex(v) }
func isLowerHex(s string) bool {
	for _, c := range s {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	return true
}
func validRedirect(v string) bool {
	u, e := url.Parse(v)
	return e == nil && u.Scheme == "https" && u.Host != "" && u.User == nil && u.RawQuery == "" && u.Fragment == "" && u.Path == "/v2/sessions/discord/callback" && u.RawPath == ""
}

func randomVerifier(r io.Reader) ([]byte, error) {
	const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"
	b := make([]byte, 64)
	for i := range b {
		x, e := readUniformIndex(r, len(chars))
		if e != nil {
			wipe(b)
			return nil, e
		}
		b[i] = chars[x]
	}
	return b, nil
}
func randomBrowserCode(r io.Reader) ([]byte, error) {
	b := make([]byte, 12)
	for i := range b {
		x, e := readUniformIndex(r, len(v2CodeAlphabet))
		if e != nil {
			wipe(b)
			return nil, e
		}
		b[i] = v2CodeAlphabet[x]
	}
	return b, nil
}

func distinctBrowserConfirmation(r io.Reader, start []byte) ([]byte, error) {
	confirm, err := randomBrowserCode(r)
	if err != nil {
		return nil, err
	}
	for bytes.Equal(start, confirm) {
		wipe(confirm)
		confirm, err = randomBrowserCode(r)
		if err != nil {
			return nil, err
		}
	}
	return confirm, nil
}
func readUniformIndex(r io.Reader, n int) (int, error) {
	var one [1]byte
	limit := 256 - (256 % n)
	for {
		if _, e := io.ReadFull(r, one[:]); e != nil {
			return 0, e
		}
		if int(one[0]) < limit {
			return int(one[0]) % n, nil
		}
	}
}
func commitment(prefix string, code []byte) [32]byte {
	b := append([]byte(prefix), code...)
	sum := sha256.Sum256(b)
	wipe(b)
	return sum
}
func enc64(b []byte) string { return base64.RawURLEncoding.EncodeToString(b) }
func dec64(s string, n int) ([]byte, error) {
	if !v2B64.MatchString(s) {
		return nil, errors.New("invalid base64url")
	}
	b, e := base64.RawURLEncoding.Strict().DecodeString(s)
	if e != nil || len(b) != n || enc64(b) != s {
		wipe(b)
		return nil, errors.New("invalid base64url")
	}
	return b, nil
}

func dec64Bytes(s []byte, n int) ([]byte, error) {
	if n < 0 || len(s) != base64.RawURLEncoding.EncodedLen(n) || !v2B64.Match(s) {
		return nil, errors.New("invalid token encoding")
	}
	out := make([]byte, n)
	ok := false
	defer func() {
		if !ok {
			wipe(out)
		}
	}()
	decoded, err := base64.RawURLEncoding.Strict().Decode(out, s)
	encoded := make([]byte, len(s))
	defer wipe(encoded)
	base64.RawURLEncoding.Encode(encoded, out)
	if err != nil || decoded != n || !bytes.Equal(encoded, s) {
		return nil, errors.New("invalid token encoding")
	}
	ok = true
	return out, nil
}

func (a *HTTPV2Authenticator) proof(key DeviceKey, pub ed25519.PublicKey, operation string, c v2Challenge, contextHash [32]byte) ([]byte, error) {
	id, e := dec64(c.ID, 16)
	if e != nil {
		return nil, e
	}
	defer wipe(id)
	nonce, e := dec64(c.Nonce, 32)
	if e != nil {
		return nil, e
	}
	defer wipe(nonce)
	state, e := dec64(c.State, 32)
	if e != nil {
		return nil, e
	}
	defer wipe(state)
	parts := [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(a.cfg.Issuer), []byte(a.cfg.Audience), []byte(operation), id, nonce, state, []byte(c.ExpiresAt), pub, contextHash[:]}
	msg := make([]byte, 0, 256)
	var n [2]byte
	for _, p := range parts {
		if len(p) > 65535 {
			return nil, errors.New("proof field too large")
		}
		binary.BigEndian.PutUint16(n[:], uint16(len(p)))
		msg = append(msg, n[:]...)
		msg = append(msg, p...)
	}
	defer wipe(msg)
	sig, e := key.Sign(msg)
	if e != nil || len(sig) != ed25519.SignatureSize || !ed25519.Verify(pub, msg, sig) {
		wipe(sig)
		return nil, errors.New("device proof failed")
	}
	return sig, nil
}

func (a *HTTPV2Authenticator) rawV2(ctx context.Context, method, path string, token Session, body []byte, expected []int) (int, http.Header, []byte, error) {
	var status int
	var headers http.Header
	var data []byte
	var reader io.Reader
	if body != nil {
		reader = bytes.NewReader(body)
	}
	err := a.cfg.HTTP.exchange(ctx, method, path, token, reader, func(resp *http.Response) error {
		if !v2CommonHeaders(resp.Header) {
			return failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		status, headers = resp.StatusCode, resp.Header.Clone()
		isExpected := false
		for _, code := range expected {
			if status == code {
				isExpected = true
				break
			}
		}
		limit := int64(maxErrorBytes)
		if isExpected {
			limit = 4096
		}
		if isExpected && (status == 202 || status == 204) {
			limit = 0
		}
		var e error
		data, e = readBody(resp, limit)
		return e
	})
	if err != nil {
		wipe(data)
		data = nil
	}
	return status, headers, data, err
}

func (a *HTTPV2Authenticator) v2Request(ctx context.Context, method, path string, token Session, body any, want int, out any, refresh bool) error {
	var raw []byte
	if body != nil {
		var e error
		raw, e = json.Marshal(body)
		if e != nil {
			return failure(StageAuthenticate, CodeInternal, nil)
		}
		defer wipe(raw)
	}
	status, h, data, err := a.rawV2(ctx, method, path, token, raw, []int{want})
	if err != nil {
		return err
	}
	defer wipe(data)
	if status != want {
		return mapV2Error(status, h, data, false, refresh)
	}
	if !hasMediaHeaders(h, "application/json") || decodeStrict(data, out) != nil ||
		path == "/v2/me" && !validMeWireShape(data) ||
		path == "/v2/sessions/refresh" && !validSessionWireShape(data, true) {
		return failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	return nil
}

func v2CommonHeaders(h http.Header) bool {
	ids := h.Values("X-Request-ID")
	return len(ids) == 1 && len(ids[0]) == 32 && isLowerHex(ids[0]) && oneHeaderValues(h, "Cache-Control", "no-store") && oneHeaderValues(h, "X-Content-Type-Options", "nosniff")
}
func oneHeaderValues(h http.Header, k, v string) bool {
	x := h.Values(k)
	return len(x) == 1 && x[0] == v
}
func hasMediaHeaders(h http.Header, media string) bool {
	v := h.Values("Content-Type")
	if len(v) != 1 {
		return false
	}
	return strings.EqualFold(strings.TrimSpace(v[0]), media) || strings.EqualFold(strings.TrimSpace(v[0]), media+"; charset=utf-8")
}
func decodeStrict(raw []byte, out any) error {
	if len(raw) > 4096 || !utf8.Valid(raw) || bytes.HasPrefix(raw, []byte{0xef, 0xbb, 0xbf}) {
		return errors.New("JSON exceeds bound")
	}
	if err := scanStrictJSON(raw); err != nil {
		return err
	}
	if err := checkExactJSONKeys(raw, out); err != nil {
		return err
	}
	d := json.NewDecoder(bytes.NewReader(raw))
	d.DisallowUnknownFields()
	if e := d.Decode(out); e != nil {
		return e
	}
	if d.Decode(new(any)) != io.EOF {
		return errors.New("trailing JSON")
	}
	return nil
}

// checkExactJSONKeys rejects unknown or case-variant top-level member names.
// encoding/json matches tags case-insensitively, so a case-variant field such as
// "Error" would otherwise decode into "error" and bypass the closed schema.
func checkExactJSONKeys(raw []byte, out any) error {
	rv := reflect.ValueOf(out)
	for rv.Kind() == reflect.Ptr {
		rv = rv.Elem()
	}
	if rv.Kind() != reflect.Struct {
		return nil
	}
	allowed := make(map[string]bool)
	for i := 0; i < rv.NumField(); i++ {
		name := strings.Split(rv.Type().Field(i).Tag.Get("json"), ",")[0]
		if name != "" && name != "-" {
			allowed[name] = true
		}
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	tok, err := dec.Token()
	if err != nil {
		return err
	}
	if delim, ok := tok.(json.Delim); !ok || delim != '{' {
		return errors.New("JSON root must be an object")
	}
	for dec.More() {
		keyTok, err := dec.Token()
		if err != nil {
			return err
		}
		key, ok := keyTok.(string)
		if !ok || !allowed[key] {
			return errors.New("unknown or case-variant JSON member")
		}
		var value json.RawMessage
		err = dec.Decode(&value)
		wipe(value)
		if err != nil {
			return err
		}
	}
	if end, err := dec.Token(); err != nil || end != json.Delim('}') {
		return errors.New("invalid JSON object")
	}
	if _, err := dec.Token(); err != io.EOF {
		return errors.New("trailing JSON")
	}
	return nil
}

func scanStrictJSON(raw []byte) error {
	return scanStrictJSONWithTokenizer(raw, scanStrictJSONTokens)
}

func scanStrictJSONWithTokenizer(raw []byte, tokenize func([]byte) error) error {
	// Validate the original bytes before redaction or Decoder.Token can see
	// them. Besides preserving malformed input for rejection, this ensures the
	// mutable redactor only processes syntactically valid JSON.
	if !json.Valid(raw) || !validJSONSurrogateEscapes(raw) {
		return errors.New("invalid JSON")
	}
	safe := redactSessionTokensForStrictScan(raw)
	defer wipe(safe)
	return tokenize(safe)
}

func scanStrictJSONTokens(raw []byte) error {
	d := json.NewDecoder(bytes.NewReader(raw))
	d.UseNumber()
	first, err := d.Token()
	if err != nil {
		return err
	}
	var value func(json.Token, int) error
	value = func(tok json.Token, depth int) error {
		delim, ok := tok.(json.Delim)
		if !ok {
			return nil
		}
		if depth >= 12 {
			return errors.New("JSON nesting exceeds limit")
		}
		switch delim {
		case '{':
			seen := map[string]struct{}{}
			for d.More() {
				key, err := d.Token()
				if err != nil {
					return err
				}
				name, ok := key.(string)
				if !ok {
					return errors.New("invalid JSON object")
				}
				if _, exists := seen[name]; exists {
					return errors.New("duplicate JSON member")
				}
				seen[name] = struct{}{}
				child, err := d.Token()
				if err != nil {
					return err
				}
				if err = value(child, depth+1); err != nil {
					return err
				}
			}
			end, err := d.Token()
			if err != nil || end != json.Delim('}') {
				return errors.New("invalid JSON object")
			}
		case '[':
			for d.More() {
				child, err := d.Token()
				if err != nil {
					return err
				}
				if err = value(child, depth+1); err != nil {
					return err
				}
			}
			end, err := d.Token()
			if err != nil || end != json.Delim(']') {
				return errors.New("invalid JSON array")
			}
		default:
			return errors.New("invalid JSON delimiter")
		}
		return nil
	}
	if err = value(first, 0); err != nil {
		return err
	}
	if _, err = d.Token(); err != io.EOF {
		return errors.New("trailing JSON")
	}
	return nil
}

// validJSONSurrogateEscapes rejects UTF-16 surrogate escapes that are not a
// consecutive high/low pair. encoding/json accepts these code units even
// though the HTTP V2 wire contract requires valid Unicode scalar values.
// The caller bounds raw before this linear byte-only scan.
func validJSONSurrogateEscapes(raw []byte) bool {
	for i := 0; i < len(raw); {
		if raw[i] != '\\' {
			i++
			continue
		}
		if i+1 >= len(raw) {
			return false
		}
		if raw[i+1] != 'u' {
			// Skip the escaped byte so escaped backslashes do not make a
			// following literal "uXXXX" look like a Unicode escape.
			i += 2
			continue
		}
		if i+6 > len(raw) {
			return false
		}
		code, ok := decodeJSONHexQuad(raw[i+2 : i+6])
		if !ok {
			return false
		}
		switch {
		case code >= 0xD800 && code <= 0xDBFF:
			if i+12 > len(raw) || raw[i+6] != '\\' || raw[i+7] != 'u' {
				return false
			}
			low, ok := decodeJSONHexQuad(raw[i+8 : i+12])
			if !ok || low < 0xDC00 || low > 0xDFFF {
				return false
			}
			i += 12
		case code >= 0xDC00 && code <= 0xDFFF:
			return false
		default:
			i += 6
		}
	}
	return true
}

// redactSessionTokensForStrictScan keeps the strict decoder's structural and
// duplicate-key checks while preventing access/refresh string contents from
// becoming immutable strings through Decoder.Token. Token bytes are restored
// only in the original bounded input, which is decoded into mutable RawMessage
// fields by v2Session.UnmarshalJSON.
func redactSessionTokensForStrictScan(raw []byte) []byte {
	if !json.Valid(raw) || !validJSONSurrogateEscapes(raw) {
		return append([]byte(nil), raw...)
	}
	safe := append([]byte(nil), raw...)
	type frame struct {
		kind            byte
		expectKey       bool
		keySensitive    bool
		pendingValue    bool
		inheritedSecret bool
	}
	stack := make([]frame, 0, 12)
	for i := 0; i < len(safe); {
		b := safe[i]
		if b == ' ' || b == '\t' || b == '\r' || b == '\n' {
			i++
			continue
		}
		switch b {
		case '{', '[':
			inherited := false
			if len(stack) != 0 {
				parent := &stack[len(stack)-1]
				inherited = parent.inheritedSecret || parent.kind == '{' && parent.pendingValue && parent.keySensitive
				if parent.kind == '{' {
					parent.pendingValue = false
					parent.keySensitive = false
				}
			}
			f := frame{kind: b, inheritedSecret: inherited}
			if b == '{' {
				f.expectKey = true
			}
			stack = append(stack, f)
			i++
		case '}', ']':
			if len(stack) != 0 {
				stack = stack[:len(stack)-1]
			}
			i++
		case ':':
			if len(stack) != 0 && stack[len(stack)-1].kind == '{' {
				stack[len(stack)-1].pendingValue = true
			}
			i++
		case ',':
			if len(stack) != 0 && stack[len(stack)-1].kind == '{' {
				f := &stack[len(stack)-1]
				f.expectKey = true
				f.pendingValue = false
				f.keySensitive = false
			}
			i++
		case '"':
			start := i + 1
			end := start
			for end < len(safe) {
				if safe[end] == '\\' {
					end += 2
					continue
				}
				if safe[end] == '"' {
					break
				}
				end++
			}
			if end >= len(safe) {
				return safe
			}
			if len(stack) != 0 {
				f := &stack[len(stack)-1]
				if f.kind == '{' && f.expectKey {
					if f.inheritedSecret {
						// Replace nested keys with a one-way digest. This keeps equal
						// keys equal for duplicate detection and distinct keys distinct,
						// without exposing their original text to Decoder.Token.
						digest := digestJSONKey(safe[i : end+1])
						var encoded [sha256.Size * 2]byte
						hex.Encode(encoded[:], digest[:])
						masked := make([]byte, 0, len(safe)+len(encoded)-(end-start-1))
						masked = append(masked, safe[:start]...)
						masked = append(masked, encoded[:]...)
						masked = append(masked, safe[end:]...)
						wipe(safe)
						safe = masked
						end = start + len(encoded)
					} else {
						var name string
						f.keySensitive = json.Unmarshal(safe[i:end+1], &name) == nil && (strings.EqualFold(name, "accessToken") || strings.EqualFold(name, "refreshToken"))
					}
					f.expectKey = false
				} else if f.inheritedSecret || f.kind == '{' && f.pendingValue && f.keySensitive {
					for j := start; j < end; j++ {
						safe[j] = 'x'
					}
					f.pendingValue = false
					f.keySensitive = false
				}
			}
			i = end + 1
		default:
			if len(stack) != 0 {
				f := &stack[len(stack)-1]
				if f.inheritedSecret || f.kind == '{' && f.pendingValue && f.keySensitive {
					end := i
					for end < len(safe) && safe[end] != ',' && safe[end] != '}' && safe[end] != ']' && safe[end] != ' ' && safe[end] != '\t' && safe[end] != '\r' && safe[end] != '\n' {
						end++
					}
					if end > i && json.Valid(safe[i:end]) {
						// Preserve valid JSON while ensuring malformed token types,
						// including nested numeric values, never reach Decoder.Token intact.
						if safe[i] == 't' || safe[i] == 'f' {
							copy(safe[i:end], "null")
							for j := i + 4; j < end; j++ {
								safe[j] = ' '
							}
						} else if safe[i] != 'n' {
							safe[i] = '0'
							for j := i + 1; j < end; j++ {
								safe[j] = ' '
							}
						}
					}
					if f.kind == '{' {
						f.pendingValue = false
						f.keySensitive = false
					}
				}
			}
			i++
		}
	}
	return safe
}

// digestJSONKey computes a duplicate-check key without constructing an
// immutable Go string. JSON escape spellings of the same key get the same
// digest, matching Decoder.Token's key comparison behavior.
func digestJSONKey(raw []byte) [32]byte {
	if len(raw) < 2 || raw[0] != '"' || raw[len(raw)-1] != '"' {
		return sha256.Sum256(raw)
	}
	decoded := make([]byte, 0, len(raw))
	for i := 1; i < len(raw)-1; {
		if raw[i] != '\\' {
			_, size := utf8.DecodeRune(raw[i : len(raw)-1])
			decoded = append(decoded, raw[i:i+size]...)
			i += size
			continue
		}
		i++
		if i >= len(raw)-1 {
			wipe(decoded)
			return sha256.Sum256(raw)
		}
		switch raw[i] {
		case '"', '\\', '/':
			decoded = append(decoded, raw[i])
			i++
		case 'b':
			decoded = append(decoded, '\b')
			i++
		case 'f':
			decoded = append(decoded, '\f')
			i++
		case 'n':
			decoded = append(decoded, '\n')
			i++
		case 'r':
			decoded = append(decoded, '\r')
			i++
		case 't':
			decoded = append(decoded, '\t')
			i++
		case 'u':
			if i+5 > len(raw)-1 {
				wipe(decoded)
				return sha256.Sum256(raw)
			}
			r, ok := decodeJSONHexQuad(raw[i+1 : i+5])
			i += 5
			if !ok {
				wipe(decoded)
				return sha256.Sum256(raw)
			}
			if 0xD800 <= r && r <= 0xDBFF && i+6 < len(raw) && raw[i] == '\\' && raw[i+1] == 'u' {
				low, lowOK := decodeJSONHexQuad(raw[i+2 : i+6])
				if lowOK && 0xDC00 <= low && low <= 0xDFFF {
					r = 0x10000 + ((r - 0xD800) << 10) + (low - 0xDC00)
					i += 6
				} else {
					r = utf8.RuneError
				}
			} else if 0xD800 <= r && r <= 0xDFFF {
				r = utf8.RuneError
			}
			var encoded [utf8.UTFMax]byte
			n := utf8.EncodeRune(encoded[:], r)
			decoded = append(decoded, encoded[:n]...)
		default:
			wipe(decoded)
			return sha256.Sum256(raw)
		}
	}
	digest := sha256.Sum256(decoded)
	wipe(decoded)
	return digest
}

func decodeJSONHexQuad(raw []byte) (rune, bool) {
	if len(raw) < 4 {
		return 0, false
	}
	var value rune
	for _, b := range raw[:4] {
		value <<= 4
		switch {
		case '0' <= b && b <= '9':
			value += rune(b - '0')
		case 'a' <= b && b <= 'f':
			value += rune(b-'a') + 10
		case 'A' <= b && b <= 'F':
			value += rune(b-'A') + 10
		default:
			return 0, false
		}
	}
	return value, true
}

func validRetryAfterValue(h http.Header, minValue, maxValue int) bool {
	v := h.Values("Retry-After")
	if len(v) != 1 {
		return false
	}
	n, e := strconv.Atoi(v[0])
	return e == nil && n >= minValue && n <= maxValue && strconv.Itoa(n) == v[0]
}

func mapV2Error(status int, h http.Header, raw []byte, interactive, refresh bool) error {
	code := CodeUnexpectedStatus
	if status >= 300 && status < 400 {
		return failure(StageAuthenticate, CodeRedirectRefused, nil)
	}
	var body struct {
		Error     string `json:"error"`
		RequestID string `json:"requestId"`
	}
	if len(raw) > 1024 {
		return failure(StageAuthenticate, code, errors.New("HTTP V2 error exceeds limit"))
	}
	if decodeErr := decodeStrict(raw, &body); decodeErr != nil {
		// Discard the raw parser error: it can echo response text and must not
		// be retained as an unwrap-able cause.
		return failure(StageAuthenticate, code, nil)
	}
	if !hasMediaHeaders(h, "application/json") {
		return failure(StageAuthenticate, code, errors.New("invalid HTTP V2 error media type"))
	}
	if !v2CommonHeaders(h) {
		return failure(StageAuthenticate, code, errors.New("invalid HTTP V2 response headers"))
	}
	if len(h.Values("X-Request-ID")) != 1 || body.RequestID != h.Get("X-Request-ID") {
		return failure(StageAuthenticate, code, errors.New("HTTP V2 request ID mismatch"))
	}
	if status == 429 || status == 503 {
		if !validRetryAfterValue(h, 1, 3600) {
			return failure(StageAuthenticate, code, nil)
		}
	} else if len(h.Values("Retry-After")) != 0 {
		return failure(StageAuthenticate, code, nil)
	}
	if status == 401 && body.Error == "unauthenticated" {
		if !oneHeaderValues(h, "WWW-Authenticate", "Bearer") {
			return failure(StageAuthenticate, code, nil)
		}
	} else if len(h.Values("WWW-Authenticate")) != 0 {
		return failure(StageAuthenticate, code, nil)
	}
	switch {
	case status == 401 && body.Error == "authentication_failed" && interactive:
		code = CodeAuthentication
	case status == 401 && body.Error == "authentication_failed" && refresh:
		code = CodeAuthentication
	case status == 401 && body.Error == "unauthenticated" && oneHeaderValues(h, "WWW-Authenticate", "Bearer"):
		code = CodeSessionExpired
	case status == 403 && body.Error == "forbidden":
		code = CodeNotEntitled
	case status == 429 && body.Error == "rate_limited" && validRetryAfterValue(h, 1, 3600):
		code = CodeRateLimited
	case status == 503 && body.Error == "not_ready" && validRetryAfterValue(h, 1, 3600):
		code = CodeUnavailable
	case status == 503 && refresh && body.Error == "refresh_not_committed" && validRetryAfterValue(h, 1, 3600):
		code = CodeUnavailable
	case status == 500 && refresh && body.Error == "refresh_outcome_unknown":
		code = CodeAuthentication
	}
	f := failure(StageAuthenticate, code, nil)
	f.refreshUncommitted = status == 503 && refresh && body.Error == "refresh_not_committed" && validRetryAfterValue(h, 1, 3600)
	return f
}

// EnrolledEndpoint validates the exact immutable HTTPS service origin used by
// the helper; redirects, endpoint discovery and proxy settings are disabled.
func EnrolledEndpoint(raw string) bool {
	u, e := url.Parse(raw)
	return e == nil && u.Scheme == "https" && u.Host != "" && u.User == nil && u.RawQuery == "" && u.Fragment == "" && u.Path == ""
}
