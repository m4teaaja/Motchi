package service

import (
	"context"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/tls"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"net"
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
	store            V2Repository
	provider         discordProvider
	rest             DiscordREST
	timeMu           sync.Mutex
	lastMono         time.Duration
	lastUTC          time.Time
	qualifiedTime    V2Clock
	crossEpoch       bool
	observation      atomic.Uint64
	epoch            string
	closed           atomic.Bool
	lifecycleMu      sync.Mutex
	timerWG          sync.WaitGroup
	shutdown         bool // guarded by lifecycleMu; set only by Close
	timerBeforeRearm func()
	timerAfterFunc   func(time.Duration, func())
	clockUnavailable atomic.Bool
	production       bool
	fenceMu          sync.Mutex
	fences           map[string]struct{}
	cleanupAttempt   func(string, string)
}

// NewDiscordV2 wires the enrolled Discord profile for the production origin.
// It requires a durable V2 repository (DurableV2Repository); a non-durable
// in-memory QA repository must use NewDiscordV2QA. Nil transport and REST use
// the live enrolled TLS transport and REST adapter, which only the durable
// production composition may reach.
func NewDiscordV2(cfg Config, store V2Repository, rest DiscordREST, transport http.RoundTripper, clock DiscordClock) (*DiscordV2, error) {
	if !packageDurableV2(store) {
		return nil, ErrUnavailable
	}
	if clock == nil {
		return nil, ErrInvalid
	}
	f, err := NewDiscordV2WithTime(cfg, store, rest, transport, func() (time.Time, time.Time, time.Duration, bool) {
		utc, mono := clock()
		return utc, utc, mono, true
	})
	if err == nil {
		f.production = true
	}
	return f, err
}

// V2Clock supplies qualified lower and upper UTC bounds and local elapsed time.
// Samples must be nonblocking, including when taken under a store guard.
// Invalid continuity must return ok=false. The durable repository must also
// establish its accepted floor and reconcile restores before accepting time.
type V2Clock func() (lower, upper time.Time, elapsed time.Duration, ok bool)

func NewDiscordV2WithTime(cfg Config, store V2Repository, rest DiscordREST, transport http.RoundTripper, clock V2Clock) (*DiscordV2, error) {
	if !packageDurableV2(store) {
		return nil, ErrUnavailable
	}
	f, err := newDiscordV2(cfg, store, rest, transport, clock, true, true)
	if err == nil {
		f.production = true
	}
	return f, err
}

// NewDiscordV2QA wires a non-durable in-memory V2 repository for owned QA
// fixtures. Unlike the production constructor it requires an explicit REST
// adapter and transport so a QA fixture can never fall back to the live
// enrolled Discord endpoints, and it does not require durability.
func NewDiscordV2QA(cfg Config, store V2Repository, rest DiscordREST, transport http.RoundTripper, clock DiscordClock) (*DiscordV2, error) {
	if rest == nil || transport == nil {
		return nil, ErrInvalid
	}
	if clock == nil {
		anchor := time.Now()
		return newDiscordV2(cfg, store, rest, transport, func() (time.Time, time.Time, time.Duration, bool) {
			now := time.Now()
			return now.UTC(), now.UTC(), now.Sub(anchor), true
		}, false, false)
	}
	return NewDiscordV2QAWithTime(cfg, store, rest, transport, func() (time.Time, time.Time, time.Duration, bool) {
		utc, mono := clock()
		return utc, utc, mono, true
	})
}

// NewDiscordV2QAWithTime is the QA analogue of NewDiscordV2WithTime.
func NewDiscordV2QAWithTime(cfg Config, store V2Repository, rest DiscordREST, transport http.RoundTripper, clock V2Clock) (*DiscordV2, error) {
	if rest == nil || transport == nil {
		return nil, ErrInvalid
	}
	return newDiscordV2(cfg, store, rest, transport, clock, true, false)
}

func newDiscordV2(cfg Config, store V2Repository, rest DiscordREST, transport http.RoundTripper, clock V2Clock, crossEpoch, live bool) (*DiscordV2, error) {
	if store == nil || clock == nil || !validPublicOrigin(cfg.PublicURL) || cfg.DiscordRedirectURI != cfg.PublicURL+discordCallback ||
		!validDiscordID(cfg.DiscordClientID) || !validDiscordID(cfg.DiscordGuildID) || !validProviderCredential(cfg.DiscordClientSecret) ||
		!validProviderCredential(cfg.DiscordBotToken) || !proofIdentifier.MatchString(cfg.ProofIssuer) || !proofIdentifier.MatchString(cfg.ProofAudience) {
		return nil, ErrInvalid
	}
	roles := []string{cfg.DiscordRoleCustomer, cfg.DiscordRoleBetaTester, cfg.DiscordRoleDeveloper, cfg.DiscordRoleAdmin}
	seen := make(map[string]bool, len(roles))
	for _, id := range roles {
		if !validDiscordID(id) || seen[id] {
			return nil, ErrInvalid
		}
		seen[id] = true
	}
	if transport == nil {
		if !live {
			return nil, ErrInvalid
		}
		// Disable HTTP/2 so the standard transport cannot transparently replay
		// an idempotent GET after REFUSED_STREAM within one provider claim.
		transport = &http.Transport{DisableKeepAlives: true, TLSNextProto: map[string]func(string, *tls.Conn) http.RoundTripper{}}
	}
	p := discordProvider{config: cfg, http: &http.Client{Transport: discordTransport{transport}, CheckRedirect: refuseDiscordRedirect}}
	if rest == nil {
		if !live {
			return nil, ErrInvalid
		}
		rest = p
	}
	epoch, err := randomToken()
	if err != nil {
		return nil, ErrUnavailable
	}
	return &DiscordV2{store: store, provider: p, rest: rest, qualifiedTime: clock,
		crossEpoch: crossEpoch, epoch: hex.EncodeToString(epoch), fences: make(map[string]struct{})}, nil
}

// RepositoryAuthorized reports whether this flow's repository composition may
// serve V2 routes and admission. See V2RepositoryAuthorized. The qa argument is
// true only for the explicit QA fixture wiring.
func (f *DiscordV2) RepositoryAuthorized(qa bool) bool {
	if f == nil {
		return false
	}
	if qa {
		return !f.production && V2RepositoryAuthorized(f.provider.config, f.store, true)
	}
	return f.production && V2RepositoryAuthorized(f.provider.config, f.store, false)
}

// Close fences the clock epoch and erases all its browser claims. The caller
// stops HTTP admission first and calls Close on service shutdown/clock reset.
func (f *DiscordV2) Close(ctx context.Context) error {
	f.lifecycleMu.Lock()
	f.shutdown = true
	f.closed.Store(true)
	f.lifecycleMu.Unlock()
	// Timer callbacks admitted before close may finish their repository work;
	// callbacks not yet admitted observe shutdown and return without starting it.
	// The wait is bounded by ctx: a stalled cleanup must not stall shutdown.
	admitted := make(chan struct{})
	go func() {
		f.timerWG.Wait()
		close(admitted)
	}()
	select {
	case <-admitted:
	case <-ctx.Done():
		return ctx.Err()
	}
	return f.store.InvalidateDiscord(ctx, f.epoch)
}

func refuseDiscordRedirect(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }

func canonicalB64(s string, size int) ([]byte, bool) {
	if len(s) != base64.RawURLEncoding.EncodedLen(size) {
		return nil, false
	}
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	return b, err == nil && len(b) == size && base64.RawURLEncoding.EncodeToString(b) == s
}

func validDiscordID(s string) bool {
	n, err := strconv.ParseUint(s, 10, 64)
	return err == nil && n != 0 && strconv.FormatUint(n, 10) == s
}

type discordChallengeInput struct {
	Operation string  `json:"operation"`
	Key       string  `json:"devicePublicKey"`
	PKCE      *string `json:"pkceChallenge,omitempty"`
	Start     *string `json:"browserStartCommitment,omitempty"`
	Confirm   *string `json:"browserConfirmCommitment,omitempty"`
}

func (f *DiscordV2) challenge(ctx context.Context, in discordChallengeInput) (Challenge, error) {
	if f.closed.Load() {
		return Challenge{}, ErrUnavailable
	}
	key, keyOK := canonicalB64(in.Key, 32)
	var pkce, start, confirm []byte
	switch in.Operation {
	case "discord":
		if in.PKCE == nil || in.Start == nil || in.Confirm == nil {
			return Challenge{}, ErrInvalid
		}
		var pkceOK, startOK, confirmOK bool
		pkce, pkceOK = canonicalB64(*in.PKCE, 32)
		start, startOK = canonicalB64(*in.Start, 32)
		confirm, confirmOK = canonicalB64(*in.Confirm, 32)
		keyOK = keyOK && pkceOK && startOK && confirmOK
	case "refresh":
		keyOK = keyOK && in.PKCE == nil && in.Start == nil && in.Confirm == nil
	default:
		keyOK = false
	}
	if !keyOK {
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
	now, err := f.timeSample()
	if err != nil {
		return Challenge{}, err
	}
	c := Challenge{ID: base64.RawURLEncoding.EncodeToString(id[:16]), Nonce: nonce, State: base64.RawURLEncoding.EncodeToString(state), ExpiresAt: now.Lower.Add(claimLifetime).UTC().Truncate(time.Second)}
	if !c.ExpiresAt.After(now.Upper) {
		return Challenge{}, ErrUnavailable
	}
	cfg := f.provider.config
	claim := DiscordClaim{Challenge: c, Epoch: f.epoch, MonoUntil: now.Mono + claimLifetime, Operation: in.Operation, Issuer: cfg.ProofIssuer, Audience: cfg.ProofAudience,
		PublicKey: [32]byte(key)}
	copy(claim.PKCE[:], pkce)
	copy(claim.Start[:], start)
	copy(claim.Confirm[:], confirm)
	if err := f.store.CreateDiscord(ctx, claim, now.Upper, now.Mono); err != nil {
		return Challenge{}, err
	}
	if f.closed.Load() {
		f.cleanup(ctx, c.ID, "flow_closed")
		return Challenge{}, ErrUnavailable
	}
	// A helper that disappears must not leave a staged code resident indefinitely.
	f.scheduleChallengeCleanup(claim)
	return c, nil
}

func (f *DiscordV2) scheduleChallengeCleanup(claim DiscordClaim) {
	f.lifecycleMu.Lock()
	// A fenced flow still cleans its claims up; only Close stops timer work.
	if f.shutdown {
		f.lifecycleMu.Unlock()
		return
	}
	now, err := f.timeSample()
	if err != nil {
		f.lifecycleMu.Unlock()
		reason := "flow_closed"
		if f.clockUnavailable.Load() {
			reason = "clock_unavailable"
		}
		f.cleanup(context.Background(), claim.ID, reason)
		return
	}
	remaining := min(claim.ExpiresAt.Sub(now.Upper), claim.MonoUntil-now.Mono)
	if remaining <= 0 {
		f.lifecycleMu.Unlock()
		f.cleanup(context.Background(), claim.ID, "expired")
		return
	}
	afterFunc := f.timerAfterFunc
	if afterFunc == nil {
		afterFunc = func(delay time.Duration, callback func()) { time.AfterFunc(delay, callback) }
	}
	afterFunc(remaining, func() {
		f.lifecycleMu.Lock()
		if f.shutdown {
			f.lifecycleMu.Unlock()
			return
		}
		f.timerWG.Add(1)
		f.lifecycleMu.Unlock()
		defer f.timerWG.Done()

		reason, _ := f.timerLiveness(&claim)
		if reason != "" {
			f.cleanup(context.Background(), claim.ID, reason)
			return
		}
		if f.timerBeforeRearm != nil {
			f.timerBeforeRearm()
		}
		// Re-sample from the original claim cutoffs at registration time. A
		// delayed callback cannot push the timer past either cutoff.
		f.scheduleChallengeCleanup(claim)
	})
	f.lifecycleMu.Unlock()
}

func (f *DiscordV2) remaining(c *DiscordClaim) time.Duration {
	if c == nil || f.closed.Load() || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
		return 0
	}
	now, err := f.timeSample()
	if err != nil {
		return 0
	}
	return min(c.ExpiresAt.Sub(now.Upper), c.MonoUntil-now.Mono)
}

func (f *DiscordV2) livenessCause(c *DiscordClaim) string {
	cause, _ := f.timerLiveness(c)
	return cause
}

func (f *DiscordV2) timerLiveness(c *DiscordClaim) (string, time.Duration) {
	now, cause := f.livenessAt(c)
	if cause != "" {
		return cause, 0
	}
	return "", min(c.ExpiresAt.Sub(now.Upper), c.MonoUntil-now.Mono)
}

// livenessAt decides liveness from one qualified sample and returns that sample.
// A caller that stamps an event time must stamp it from this sample, so the
// stamp is never after the instant that decided liveness. The cause matches
// timerLiveness exactly.
func (f *DiscordV2) livenessAt(c *DiscordClaim) (V2Time, string) {
	if f.clockUnavailable.Load() {
		return V2Time{}, "clock_unavailable"
	}
	if f.closed.Load() || c == nil || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
		return V2Time{}, "flow_closed"
	}
	now, err := f.timeSample()
	if err != nil {
		return V2Time{}, "clock_unavailable"
	}
	// Close may race the qualified sample. Recheck it before declaring the
	// claim live or choosing an expiry reason.
	if f.clockUnavailable.Load() {
		return V2Time{}, "clock_unavailable"
	}
	if f.closed.Load() {
		return V2Time{}, "flow_closed"
	}
	if min(c.ExpiresAt.Sub(now.Upper), c.MonoUntil-now.Mono) <= 0 {
		return V2Time{}, "expired"
	}
	return now, ""
}

func (f *DiscordV2) cleanup(parent context.Context, id, reason string) {
	if reason == "" {
		return
	}
	ctx, cancel := context.WithTimeout(context.WithoutCancel(parent), time.Second)
	defer cancel()
	if f.cleanupAttempt != nil {
		defer f.cleanupAttempt(id, reason)
	}
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if c == nil || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
			return nil
		}
		now, sampleErr := f.timeSample()
		at := now.Lower
		if sampleErr != nil {
			// Use the last qualified UTC sample; never substitute an unqualified wall clock.
			f.timeMu.Lock()
			at = f.lastUTC
			f.timeMu.Unlock()
		}
		audit := f.auditAt(ctx, c, "discord.cleanup", "deny", reason, at)
		c.Terminate()
		auditErr := tx.Audit(audit)
		if auditErr != nil && !packageDurableV2(f.store) {
			// The in-memory QA adapter is not authoritative. Preserve credential
			// erasure if its optional audit sink is unavailable; the durable
			// repository must reject this mutation without its mandatory audit.
			return nil
		}
		return auditErr
	})
	if err != nil {
		// An unconfirmed cleanup fences all claims in this epoch.
		f.lifecycleMu.Lock()
		f.closed.Store(true)
		f.lifecycleMu.Unlock()
		if !packageDurableV2(f.store) {
			// The in-memory QA adapter has no durable guard or authority. Keep
			// the historical best-effort credential erasure when its audit sink
			// fails; durable stores never take this path.
			_ = f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, _ DiscordTransaction) error {
				if c != nil && c.Epoch == f.epoch && c.Phase != DiscordTerminal {
					c.Terminate()
				}
				return nil
			})
		}
		if discarder, ok := f.store.(interface{ discardDiscordCode(string) }); ok {
			discarder.discardDiscordCode(id)
		}
	}
}

// Inspect liveness at the serialization point. Expiration erases all retained
// credentials even when the client is asking only for a static page.
func (f *DiscordV2) live(c *DiscordClaim) bool {
	if f.livenessCause(c) == "" {
		return true
	}
	if c != nil {
		c.Terminate()
	}
	return false
}

func (f *DiscordV2) liveAt(c *DiscordClaim, now V2Time) bool {
	if c == nil || f.closed.Load() || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
		return false
	}
	return min(c.ExpiresAt.Sub(now.Upper), c.MonoUntil-now.Mono) > 0
}

func (f *DiscordV2) audit(ctx context.Context, c *DiscordClaim, action, outcome, reason string) DiscordAudit {
	_, _ = f.timeSample()
	f.timeMu.Lock()
	utc := f.lastUTC
	f.timeMu.Unlock()
	return f.auditAt(ctx, c, action, outcome, reason, utc)
}

func (f *DiscordV2) auditAt(ctx context.Context, c *DiscordClaim, action, outcome, reason string, utc time.Time) DiscordAudit {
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
	pkce := sha256.Sum256([]byte(p.Verifier))
	return c.Operation == "discord" && hmac.Equal(c.PKCE[:], pkce[:]) &&
		verifyV2Proof(c, p.State, p.Proof, key, pkce)
}

func verifyV2Proof(c *DiscordClaim, stateText, proofText string, key []byte, binding [32]byte) bool {
	if c.State != stateText || !hmac.Equal(c.PublicKey[:], key) {
		return false
	}
	proof, _ := canonicalB64(proofText, 64)
	id, _ := canonicalB64(c.ID, 16)
	state, _ := canonicalB64(c.State, 32)
	var transcript []byte
	for _, field := range [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(c.Issuer), []byte(c.Audience), []byte(c.Operation), id, c.Nonce, state,
		[]byte(c.ExpiresAt.Format(time.RFC3339)), c.PublicKey[:], binding[:]} {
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
	var cleanupReason string
	submission := sha256.Sum256([]byte(strconv.FormatBool(p.Remember) + ":" + hwid))
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: p.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		outcome = ErrUnauth
		if c == nil {
			return nil
		}
		now, cause := f.livenessAt(c)
		if cause != "" {
			// A spent claim has nothing left to clean up after a failed audit.
			if c.Phase != DiscordTerminal {
				cleanupReason = cause
			}
			c.Terminate()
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
			// The reservation and its audit row commit before any provider work.
			c.Phase, c.Submission = DiscordExchanging, submission
			work = *c
			c.Code = ""
			return f.auditAllow(ctx, c, tx, "discord.poll", "claimed", now)
		case DiscordApproved:
			// The issuance reservation and its audit row commit before membership work.
			c.Phase = DiscordIssuing
			work = *c
			return f.auditAllow(ctx, c, tx, "discord.poll", "issuing", now)
		}
		return nil
	})
	if err != nil {
		if cleanupReason != "" {
			f.cleanup(ctx, p.ID, cleanupReason)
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
		if providerOutage(err) && ctx.Err() == nil {
			return f.providerUnavailable(ctx, work.ID, DiscordExchanging)
		}
		return f.claimFailure(ctx, work.ID, err)
	}
	if f.remaining(work) <= 0 || ctx.Err() != nil {
		return f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	identityCtx, cancel := context.WithTimeout(ctx, providerBudget)
	identity, err := f.rest.Identity(identityCtx, token)
	token = ""
	if identityCtx.Err() != nil && err == nil {
		err = ErrUnavailable
	}
	cancel()
	if err != nil || !validIdentity(identity) {
		if err == nil {
			err = ErrUnauth
		}
		if providerOutage(err) && ctx.Err() == nil {
			return f.providerUnavailable(ctx, work.ID, DiscordExchanging)
		}
		return f.claimFailure(ctx, work.ID, err)
	}
	decision, err := randomToken()
	if err != nil {
		return ErrUnavailable
	}
	var stored bool
	err = f.store.UpdateDiscord(ctx, DiscordSelector{ID: work.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		now, cause := f.livenessAt(c)
		if cause != "" {
			if c != nil {
				c.Terminate()
			}
			return nil
		}
		if c.Phase == DiscordExchanging && ctx.Err() == nil {
			c.Phase, c.Identity, c.Decision = DiscordAwaitingApproval, identity, [32]byte(decision)
			stored = true
			// The verified identity commits with its audit row; the actor is the D
			// pseudonym derived from the identity just stored. Both use one sample.
			return f.auditAllow(ctx, c, tx, "discord.provider", "identity_verified", now)
		}
		return nil
	})
	if !stored || err != nil {
		return f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	return nil
}

// auditAllow stages a pinned success row. Its event time is the lower bound of
// the sample that the caller used for its liveness decision, so the row can never
// be stamped after the cutoff that admitted the transition.
func (f *DiscordV2) auditAllow(ctx context.Context, c *DiscordClaim, tx DiscordTransaction, action, reason string, now V2Time) error {
	return tx.Audit(f.auditAt(ctx, c, action, "allow", reason, now.Lower))
}

func (f *DiscordV2) claimFailure(ctx context.Context, id string, cause error) error {
	ctx, cancel := context.WithTimeout(context.WithoutCancel(ctx), time.Second)
	defer cancel()
	result := error(ErrUnauth)
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if c == nil || c.Epoch != f.epoch || c.Phase == DiscordTerminal {
			return nil
		}
		_, livenessCause := f.livenessAt(c)
		if livenessCause != "" {
			if err := tx.Audit(f.audit(ctx, c, "discord.cleanup", "deny", livenessCause)); err != nil {
				return err
			}
			c.Terminate()
			return nil
		}
		if errors.Is(cause, ErrUnauth) || errors.Is(cause, ErrForbidden) {
			if err := tx.Audit(f.audit(ctx, c, "discord.provider", "deny", "provider_denial")); err != nil {
				return err
			}
			result = cause
		} else {
			result = &APIError{Status: 503, Code: "not_ready", RetryAfter: 1}
		}
		c.Terminate()
		return nil
	})
	if err != nil {
		return ErrUnavailable
	}
	return result
}

// providerUnavailable terminalizes only the phase whose provider operation
// failed. The outage hint is returned only after the terminal state and its
// denial row have both been committed by the repository.
func (f *DiscordV2) providerUnavailable(parent context.Context, id string, phase DiscordPhase) error {
	ctx, cancel := context.WithTimeout(context.WithoutCancel(parent), time.Second)
	defer cancel()
	var committed bool
	var outcome error
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: id}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if c == nil {
			return nil
		}
		// A timer may have committed the terminal transition first. Preserve
		// expiry's generic authentication result by checking the immutable
		// original cutoffs even though the phase is already terminal.
		if c.Phase == DiscordTerminal {
			now, timeErr := f.timeSample()
			if timeErr == nil && (c.ExpiresAt.Sub(now.Upper) <= 0 || c.MonoUntil-now.Mono <= 0) {
				outcome = ErrUnauth
			}
			return nil
		}
		if c.Phase != phase {
			return nil
		}
		now, cause := f.livenessAt(c)
		if cause != "" {
			if auditErr := tx.Audit(f.audit(ctx, c, "discord.cleanup", "deny", cause)); auditErr != nil {
				return auditErr
			}
			c.Terminate()
			outcome = ErrUnauth
			return nil
		}
		// Checked after the sample: expiry keeps precedence over cancellation.
		if parent.Err() != nil {
			outcome = ErrUnauth
			return nil
		}
		if err := tx.Audit(f.auditAt(ctx, c, "discord.provider", "deny", "provider_unavailable", now.Lower)); err != nil {
			return err
		}
		c.Terminate()
		committed = true
		return nil
	})
	// A staged outcome counts only once the repository decision succeeded.
	if err == nil && outcome != nil {
		return outcome
	}
	if err != nil || !committed {
		return errors.Join(&APIError{Status: 503, Code: "not_ready", RetryAfter: 1}, errProviderUnavailableUncommitted)
	}
	return &APIError{Status: 503, Code: "not_ready", RetryAfter: 10}
}

var errProviderUnavailableUncommitted = errors.New("provider outage terminal transition was not committed")

// providerOutage reports whether a provider-seam error is an outage: the
// client's unavailable category or a raw transport failure. Anything else,
// including cancellation and unknown local errors, is not.
func providerOutage(err error) bool {
	// A definitive denial or cancellation wins over any transport wrapper.
	for _, definitive := range []error{ErrUnauth, ErrForbidden, ErrNotFound, context.Canceled} {
		if errors.Is(err, definitive) {
			return false
		}
	}
	var transport net.Error
	return errors.Is(err, ErrUnavailable) || errors.Is(err, io.ErrUnexpectedEOF) || errors.As(err, &transport)
}

func hwidDigest(key []byte, value string) string {
	h := hmac.New(sha256.New, key)
	_, _ = h.Write([]byte("v2.hwid:" + value))
	return hex.EncodeToString(h.Sum(nil))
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
func strictV2JSON(b []byte) bool {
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
