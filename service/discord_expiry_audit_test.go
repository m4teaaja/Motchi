package service

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// S07 package 4 expiry, cleanup and provider-classification audit. These tests
// exercise the production code paths with in-memory repositories and fake
// provider transports; they do not change production behavior.

const (
	expiryEpoch    = "epoch"
	expiryAccount  = "123456789012345678"
	expiryVerifier = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	expiryHWID     = "qa-disposable-hwid"
)

var expiryNow = time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)

// expiryClock is a qualified clock whose UTC and monotonic readings move only forward.
type expiryClock struct {
	mu   sync.Mutex
	utc  time.Time
	mono time.Duration
}

func (c *expiryClock) sample() (time.Time, time.Time, time.Duration, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.utc, c.utc, c.mono, true
}

// crossExpiryCutoff moves one original cutoff past the claim lifetime. The
// other clock source is left inside its cutoff.
func crossExpiryCutoff(c *expiryClock, kind string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if kind == "utc" {
		c.utc = expiryNow.Add(claimLifetime + time.Second)
		return
	}
	c.mono = claimLifetime + time.Second
}

// expiryStore runs a hook immediately before the repository visit, so a test can
// model a cutoff that is crossed only inside the serialized transition.
type expiryStore struct {
	*cleanupTestStore
	beforeVisit func()
}

func (s expiryStore) UpdateDiscord(ctx context.Context, selector DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	if s.beforeVisit != nil {
		s.beforeVisit()
	}
	return s.cleanupTestStore.UpdateDiscord(ctx, selector, visit)
}

type expiryREST struct {
	identity   func(context.Context, string) (DiscordIdentity, error)
	membership func(context.Context, string) (DiscordMembership, error)
}

func (r expiryREST) Identity(ctx context.Context, token string) (DiscordIdentity, error) {
	if r.identity == nil {
		return DiscordIdentity{}, ErrUnavailable
	}
	return r.identity(ctx, token)
}

func (r expiryREST) Membership(ctx context.Context, account string) (DiscordMembership, error) {
	if r.membership == nil {
		return DiscordMembership{}, ErrUnavailable
	}
	return r.membership(ctx, account)
}

func expiryBytes(seed byte, n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = seed + byte(i)
	}
	return b
}

// expiryClaim builds a claim that verifies against expiryVerifier and the returned device key.
func expiryClaim(phase DiscordPhase) (DiscordClaim, ed25519.PrivateKey) {
	seed := sha256.Sum256([]byte("S07F expiry audit disposable device"))
	key := ed25519.NewKeyFromSeed(seed[:])
	cfg := validFlowConfig()
	c := DiscordClaim{
		Challenge: Challenge{ID: base64.RawURLEncoding.EncodeToString(expiryBytes(1, 16)), Nonce: expiryBytes(2, 32),
			State: base64.RawURLEncoding.EncodeToString(expiryBytes(3, 32)), ExpiresAt: expiryNow.Add(claimLifetime)},
		Epoch: expiryEpoch, Issuer: cfg.ProofIssuer, Audience: cfg.ProofAudience, Operation: "discord",
		MonoUntil: claimLifetime, Phase: phase, PKCE: sha256.Sum256([]byte(expiryVerifier)),
	}
	copy(c.PublicKey[:], key.Public().(ed25519.PublicKey))
	return c, key
}

// expiryProof signs the device-proof transcript exactly as verifyV2Proof reconstructs it.
func expiryProof(c DiscordClaim, key ed25519.PrivateKey) string {
	id, _ := canonicalB64(c.ID, 16)
	state, _ := canonicalB64(c.State, 32)
	var transcript []byte
	for _, field := range [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(c.Issuer), []byte(c.Audience), []byte(c.Operation), id, c.Nonce, state,
		[]byte(c.ExpiresAt.Format(time.RFC3339)), c.PublicKey[:], c.PKCE[:]} {
		transcript = binary.BigEndian.AppendUint16(transcript, uint16(len(field)))
		transcript = append(transcript, field...)
	}
	return base64.RawURLEncoding.EncodeToString(ed25519.Sign(key, transcript))
}

func expiryRows(store *cleanupTestStore, action, outcome, reason string) []DiscordAudit {
	var rows []DiscordAudit
	for _, e := range store.audits {
		if e.Action == action && e.Outcome == outcome && e.Reason == reason {
			rows = append(rows, e)
		}
	}
	return rows
}

func requireExpiryRows(t *testing.T, store *cleanupTestStore, action, outcome, reason string, want int) {
	t.Helper()
	if got := len(expiryRows(store, action, outcome, reason)); got != want {
		t.Fatalf("%s/%s/%s rows = %d, want %d (all rows %+v)", action, outcome, reason, got, want, store.audits)
	}
}

func expiryClockFunc(c *expiryClock) V2Clock { return c.sample }

// A. providerUnavailable after the timer committed the terminal state.

func TestProviderUnavailableTerminalAfterCutoffIsAuthenticationDenial(t *testing.T) {
	for _, kind := range []string{"utc", "monotonic"} {
		t.Run(kind, func(t *testing.T) {
			clock := &expiryClock{utc: expiryNow}
			store := &cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: expiryNow.Add(time.Minute)},
				Epoch: expiryEpoch, MonoUntil: time.Minute, Phase: DiscordTerminal}}
			crossExpiryCutoff(clock, kind)
			flow := &DiscordV2{store: store, epoch: expiryEpoch, qualifiedTime: clock.sample}
			err := flow.providerUnavailable(context.Background(), "claim", DiscordExchanging)
			var api *APIError
			if errors.As(err, &api) || !errors.Is(err, ErrUnauth) {
				t.Fatalf("terminal %s-expired outage = %v, want ErrUnauth (401) not the generic 503", kind, err)
			}
			rr := httptest.NewRecorder()
			discordError(rr, err)
			if rr.Code != http.StatusUnauthorized || rr.Header().Get("Retry-After") != "" {
				t.Fatalf("wire response = %d Retry-After %q, want 401 without Retry-After", rr.Code, rr.Header().Get("Retry-After"))
			}
			if store.claim.Phase != DiscordTerminal || len(store.audits) != 0 {
				t.Fatalf("already-terminal claim changed: phase %v, rows %+v", store.claim.Phase, store.audits)
			}
		})
	}
}

func TestProviderUnavailableTerminalWithoutCutoffStaysGenericOutage(t *testing.T) {
	// Boundary guard: neither original cutoff has passed, so the response stays
	// the uncommitted generic 503. HEAD also satisfies this case.
	clock := &expiryClock{utc: expiryNow}
	store := &cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: expiryNow.Add(time.Minute)},
		Epoch: expiryEpoch, MonoUntil: time.Minute, Phase: DiscordTerminal}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, qualifiedTime: clock.sample}
	err := flow.providerUnavailable(context.Background(), "claim", DiscordExchanging)
	var api *APIError
	if !errors.As(err, &api) || api.Status != 503 || api.RetryAfter != 1 || !errors.Is(err, errProviderUnavailableUncommitted) {
		t.Fatalf("terminal unexpired outage = %v, want the generic uncommitted 503 with Retry-After 1", err)
	}
	if len(store.audits) != 0 {
		t.Fatalf("terminal unexpired outage wrote rows: %+v", store.audits)
	}
}

// B. Membership or a cutoff crossing before the issuance visit.

func TestIssueCutoffAfterMembershipCommitsOneAuditedExpiry(t *testing.T) {
	for _, kind := range []string{"utc", "monotonic"} {
		t.Run("expired after membership/"+kind, func(t *testing.T) {
			clock := &expiryClock{utc: expiryNow}
			claim, _ := expiryClaim(DiscordIssuing)
			claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
			store := &cleanupTestStore{claim: &claim}
			rest := expiryREST{membership: func(context.Context, string) (DiscordMembership, error) {
				crossExpiryCutoff(clock, kind)
				return DiscordMembership{InGuild: true, RoleIDs: []string{"3"}}, nil
			}}
			flow := &DiscordV2{store: store, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
			_, err := flow.issue(context.Background(), claim, make([]byte, 32), expiryHWID, false)
			if !errors.Is(err, ErrUnauth) || errors.Is(err, ErrUnavailable) {
				t.Fatalf("issue after membership expiry = %v, want ErrUnauth", err)
			}
			requireExpiryRows(t, store, "discord.cleanup", "deny", "expired", 1)
			if len(store.audits) != 1 || store.claim.Phase != DiscordTerminal {
				t.Fatalf("claim/rows = phase %v, rows %+v; want terminal with one cleanup row", store.claim.Phase, store.audits)
			}
		})
		t.Run("expired inside issuance visit/"+kind, func(t *testing.T) {
			clock := &expiryClock{utc: expiryNow}
			claim, _ := expiryClaim(DiscordIssuing)
			claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
			base := &cleanupTestStore{claim: &claim}
			store := expiryStore{cleanupTestStore: base, beforeVisit: func() { crossExpiryCutoff(clock, kind) }}
			rest := expiryREST{membership: func(context.Context, string) (DiscordMembership, error) {
				return DiscordMembership{InGuild: true, RoleIDs: []string{"3"}}, nil
			}}
			flow := &DiscordV2{store: store, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
			_, err := flow.issue(context.Background(), claim, make([]byte, 32), expiryHWID, false)
			if !errors.Is(err, ErrUnauth) || errors.Is(err, ErrUnavailable) {
				t.Fatalf("issue with expiry inside visit = %v, want ErrUnauth", err)
			}
			requireExpiryRows(t, base, "discord.cleanup", "deny", "expired", 1)
			if len(base.audits) != 1 || base.claim.Phase != DiscordTerminal {
				t.Fatalf("claim/rows = phase %v, rows %+v; want terminal with one cleanup row", base.claim.Phase, base.audits)
			}
			requireExpiryRows(t, base, "discord.issue", "allow", "approved", 0)
		})
	}
}

// C. Definitive provider results that return after the provider budget.

// expiryAfterBudget blocks until the provider budget context expires and then
// returns the definitive answer. The budget is the production providerBudget.
func expiryAfterBudget[T any](ctx context.Context, answer T, err error) (T, error) {
	<-ctx.Done()
	return answer, err
}

func TestExchangeDefinitiveIdentityDenialAfterBudgetStaysAuthentication(t *testing.T) {
	t.Parallel()
	claim, _ := expiryClaim(DiscordExchanging)
	claim.Code = "disposable-code"
	store := &cleanupTestStore{claim: &claim}
	clock := &expiryClock{utc: expiryNow}
	provider := discordProvider{config: validFlowConfig(), http: &http.Client{Transport: providerRoundTripFunc(func(r *http.Request) (*http.Response, error) {
		return expiryResponse(r, http.StatusOK, `{"access_token":"opaque-token-C","token_type":"Bearer"}`), nil
	})}}
	rest := expiryREST{identity: func(ctx context.Context, _ string) (DiscordIdentity, error) {
		return expiryAfterBudget(ctx, DiscordIdentity{}, ErrUnauth)
	}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, provider: provider, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	work := *store.claim
	err := flow.exchange(context.Background(), &work, expiryVerifier)
	var api *APIError
	if errors.As(err, &api) || !errors.Is(err, ErrUnauth) {
		t.Fatalf("late definitive identity denial = %v, want ErrUnauth (401)", err)
	}
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_denial", 1)
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 0)
	if store.claim.Phase != DiscordTerminal {
		t.Fatalf("claim phase = %v, want terminal", store.claim.Phase)
	}
}

func TestExchangeSuccessAfterBudgetStaysUnavailable(t *testing.T) {
	t.Parallel()
	claim, _ := expiryClaim(DiscordExchanging)
	claim.Code = "disposable-code"
	store := &cleanupTestStore{claim: &claim}
	clock := &expiryClock{utc: expiryNow}
	provider := discordProvider{config: validFlowConfig(), http: &http.Client{Transport: providerRoundTripFunc(func(r *http.Request) (*http.Response, error) {
		return expiryResponse(r, http.StatusOK, `{"access_token":"opaque-token-C","token_type":"Bearer"}`), nil
	})}}
	rest := expiryREST{identity: func(ctx context.Context, _ string) (DiscordIdentity, error) {
		return expiryAfterBudget(ctx, DiscordIdentity{UserID: expiryAccount, Username: "qa"}, nil)
	}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, provider: provider, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	work := *store.claim
	err := flow.exchange(context.Background(), &work, expiryVerifier)
	var api *APIError
	if !errors.As(err, &api) || api.Status != 503 || api.RetryAfter != 10 {
		t.Fatalf("late identity success = %v, want the outage 503 with Retry-After 10", err)
	}
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 1)
}

func TestIssueDefinitiveMembershipDenialAfterBudgetStaysAuthentication(t *testing.T) {
	t.Parallel()
	claim, _ := expiryClaim(DiscordIssuing)
	claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
	store := &cleanupTestStore{claim: &claim}
	clock := &expiryClock{utc: expiryNow}
	rest := expiryREST{membership: func(ctx context.Context, _ string) (DiscordMembership, error) {
		return expiryAfterBudget(ctx, DiscordMembership{}, ErrUnauth)
	}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	_, err := flow.issue(context.Background(), claim, make([]byte, 32), expiryHWID, false)
	var api *APIError
	if errors.As(err, &api) || !errors.Is(err, ErrUnauth) {
		t.Fatalf("late definitive membership denial = %v, want ErrUnauth (401)", err)
	}
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_denial", 1)
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 0)
	if store.claim.Phase != DiscordTerminal {
		t.Fatalf("claim phase = %v, want terminal", store.claim.Phase)
	}
}

func TestIssueMembershipSuccessAfterBudgetStaysUnavailable(t *testing.T) {
	t.Parallel()
	claim, _ := expiryClaim(DiscordIssuing)
	claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
	store := &cleanupTestStore{claim: &claim}
	clock := &expiryClock{utc: expiryNow}
	rest := expiryREST{membership: func(ctx context.Context, _ string) (DiscordMembership, error) {
		return expiryAfterBudget(ctx, DiscordMembership{InGuild: true, RoleIDs: []string{"3"}}, nil)
	}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	_, err := flow.issue(context.Background(), claim, make([]byte, 32), expiryHWID, false)
	var api *APIError
	if !errors.As(err, &api) || api.Status != 503 || api.RetryAfter != 10 {
		t.Fatalf("late membership success = %v, want the outage 503 with Retry-After 10", err)
	}
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 1)
}

// D. The production transport must not negotiate HTTP/2 for provider GETs.

func TestDefaultProviderTransportDoesNotNegotiateHTTP2(t *testing.T) {
	clock := func() (time.Time, time.Time, time.Duration, bool) { return expiryNow, expiryNow, 0, true }
	flow, err := newDiscordV2(validFlowConfig(), newDurableV2Composition(&cleanupTestStore{}), nil, nil, clock, true, true)
	if err != nil {
		t.Fatal(err)
	}
	tr, ok := flow.provider.http.Transport.(discordTransport).RoundTripper.(*http.Transport)
	if !ok {
		t.Fatal("default provider transport is not the standard *http.Transport")
	}
	// A non-nil empty TLSNextProto is the documented way to disable HTTP/2 on a Transport.
	if tr.TLSNextProto == nil || len(tr.TLSNextProto) != 0 {
		t.Errorf("default provider transport leaves HTTP/2 enabled (TLSNextProto nil=%t)", tr.TLSNextProto == nil)
	}
	// Model a TLS-configured client that would attempt HTTP/2. A local TLS
	// server with EnableHTTP2 records the protocol the production transport used.
	var protoMajor atomic.Int32
	srv := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		protoMajor.Store(int32(r.ProtoMajor))
		w.WriteHeader(http.StatusOK)
	}))
	srv.EnableHTTP2 = true
	srv.StartTLS()
	defer srv.Close()
	pool := x509.NewCertPool()
	pool.AddCert(srv.Certificate())
	tr.TLSClientConfig = &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS12}
	tr.ForceAttemptHTTP2 = true
	req, err := http.NewRequest(http.MethodGet, srv.URL, nil)
	if err != nil {
		t.Fatal(err)
	}
	resp, err := tr.RoundTrip(req)
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if got := protoMajor.Load(); got != 1 || resp.ProtoMajor != 1 {
		t.Fatalf("provider GET used HTTP/%d (client HTTP/%d), want HTTP/1.x", got, resp.ProtoMajor)
	}
}

// E. Provider failures through every poll call site, the real discordProvider
// client, a fake RoundTripper, and the HTTP poll handler.

// Synthetic HMAC key for this test only.
var expiryBindingKey = strings.Repeat("e", 32)

func expiryResponse(r *http.Request, status int, body string) *http.Response {
	return &http.Response{StatusCode: status, Header: make(http.Header), Body: io.NopCloser(strings.NewReader(body)), Request: r}
}

func expiryFailure(r *http.Request, outcome string) (*http.Response, error) {
	switch outcome {
	case "timeout":
		// Answer only when the production provider budget ends the request.
		<-r.Context().Done()
		return nil, r.Context().Err()
	case "transport_failure":
		return nil, io.ErrUnexpectedEOF
	case "rate_limited":
		return expiryResponse(r, http.StatusTooManyRequests, "ignored"), nil
	case "server_error":
		return expiryResponse(r, http.StatusBadGateway, "ignored"), nil
	case "refused_redirect":
		resp := expiryResponse(r, http.StatusFound, "")
		resp.Header.Set("Location", "https://discord.com/elsewhere")
		return resp, nil
	case "malformed_response":
		return expiryResponse(r, http.StatusOK, `{"id":"1","id":"2","access_token":"a","access_token":"b"}`), nil
	}
	return nil, errors.New("unknown outcome")
}

// expiryProviderRouter fails only the named operation and answers the others
// with valid provider responses, so each poll call site is reached in turn.
func expiryProviderRouter(operation, outcome string) providerRoundTripFunc {
	return func(r *http.Request) (*http.Response, error) {
		var op, ok string
		switch url := r.URL.String(); {
		case url == discordToken:
			op, ok = "redemption", `{"access_token":"opaque-token-E","token_type":"Bearer"}`
		case url == discordUser:
			op, ok = "identity", `{"id":"`+expiryAccount+`","username":"qa"}`
		case strings.HasPrefix(url, discordAPI+"/guilds/"):
			op, ok = "membership", `{"roles":["3"]}`
		default:
			return nil, errors.New("unexpected provider URL")
		}
		if op != operation {
			return expiryResponse(r, http.StatusOK, ok), nil
		}
		return expiryFailure(r, outcome)
	}
}

func TestDiscordPollProviderFailureMatrixAcrossCallSites(t *testing.T) {
	phases := map[string]DiscordPhase{"redemption": DiscordAvailable, "identity": DiscordAvailable, "membership": DiscordApproved}
	for _, operation := range []string{"redemption", "identity", "membership"} {
		for _, outcome := range []string{"timeout", "transport_failure", "rate_limited", "server_error", "refused_redirect", "malformed_response"} {
			t.Run(operation+"/"+outcome, func(t *testing.T) {
				claim, key := expiryClaim(phases[operation])
				claim.Code = "disposable-code"
				claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
				digest := hwidDigest([]byte(expiryBindingKey), expiryHWID)
				claim.Submission = sha256.Sum256([]byte("false:" + digest))
				store := &cleanupTestStore{claim: &claim}
				clock := &expiryClock{utc: expiryNow}
				flow, err := newDiscordV2(validFlowConfig(), newDurableV2Composition(store), nil, expiryProviderRouter(operation, outcome), expiryClockFunc(clock), true, true)
				if err != nil {
					t.Fatal(err)
				}
				// Each constructed flow draws its own clock epoch; the claim must belong to it.
				store.claim.Epoch = flow.epoch
				server := &Server{DiscordV2: flow, Config: ServerConfig{V2BindingKey: []byte(expiryBindingKey), V2QA: true}}
				body, _ := json.Marshal(map[string]any{"pkceVerifier": expiryVerifier, "challengeId": claim.ID, "state": claim.State,
					"deviceProof": expiryProof(claim, key), "devicePublicKey": base64.RawURLEncoding.EncodeToString(claim.PublicKey[:]),
					"hwidSignal": expiryHWID, "remember": false})
				req := httptest.NewRequest(http.MethodPost, discordPollPath, strings.NewReader(string(body)))
				req.Host = "motchi.example"
				req.TLS = &tls.ConnectionState{}
				req.RemoteAddr = "192.0.2.10:12345"
				req.Header.Set("Content-Type", "application/json")
				rec := httptest.NewRecorder()
				server.QAHandler().ServeHTTP(rec, req)

				outage := outcome != "refused_redirect" && outcome != "malformed_response"
				wantStatus, wantRetry, wantReason, wantCode := http.StatusUnauthorized, "", "provider_denial", "authentication_failed"
				if outage {
					wantStatus, wantRetry, wantReason, wantCode = http.StatusServiceUnavailable, "10", "provider_unavailable", "not_ready"
				}
				if rec.Code != wantStatus || rec.Header().Get("Retry-After") != wantRetry {
					t.Fatalf("status %d Retry-After %q, want %d Retry-After %q (body %s)", rec.Code, rec.Header().Get("Retry-After"), wantStatus, wantRetry, rec.Body.String())
				}
				var got map[string]string
				if json.Unmarshal(rec.Body.Bytes(), &got) != nil || got["error"] != wantCode {
					t.Fatalf("error body = %s, want error %q", rec.Body.String(), wantCode)
				}
				if store.claim.Phase != DiscordTerminal || store.claim.Code != "" {
					t.Fatalf("claim phase %v code %q, want terminal with no code", store.claim.Phase, store.claim.Code)
				}
				requireExpiryRows(t, store, "discord.provider", "deny", wantReason, 1)
				if outage {
					requireExpiryRows(t, store, "discord.provider", "deny", "provider_denial", 0)
				} else {
					requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 0)
				}
				requireExpiryRows(t, store, "discord.cleanup", "deny", "expired", 0)
				wantPoll := "claimed"
				if operation == "membership" {
					wantPoll = "issuing"
				}
				requireExpiryRows(t, store, "discord.poll", "allow", wantPoll, 1)
			})
		}
	}
}

// refusingStore models a cutoff passing while issuance waits for the repository:
// the first call fails with the canceled context and never runs its visit.
type refusingStore struct {
	*cleanupTestStore
	clock *expiryClock
	calls *int
}

func (s refusingStore) UpdateDiscord(ctx context.Context, selector DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	*s.calls++
	if *s.calls == 1 {
		crossExpiryCutoff(s.clock, "utc")
		return context.DeadlineExceeded
	}
	return s.cleanupTestStore.UpdateDiscord(ctx, selector, visit)
}

func TestIssueCutoffWhileWaitingForRepositoryIsAuthenticationDenial(t *testing.T) {
	clock := &expiryClock{utc: expiryNow}
	claim, _ := expiryClaim(DiscordIssuing)
	claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
	base := &cleanupTestStore{claim: &claim}
	rest := expiryREST{membership: func(context.Context, string) (DiscordMembership, error) {
		return DiscordMembership{InGuild: true, RoleIDs: []string{"3"}}, nil
	}}
	flow := &DiscordV2{store: refusingStore{base, clock, new(int)}, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	_, err := flow.issue(context.Background(), claim, make([]byte, 32), expiryHWID, false)
	if !errors.Is(err, ErrUnauth) || errors.Is(err, ErrUnavailable) {
		t.Fatalf("cutoff during repository wait = %v, want ErrUnauth", err)
	}
	requireExpiryRows(t, base, "discord.cleanup", "deny", "expired", 1)
}

func TestIssueNonMemberAfterBudgetIsNotAnOutage(t *testing.T) {
	t.Parallel()
	claim, _ := expiryClaim(DiscordIssuing)
	claim.Identity = DiscordIdentity{UserID: expiryAccount, Username: "qa"}
	store := &cleanupTestStore{claim: &claim}
	clock := &expiryClock{utc: expiryNow}
	rest := expiryREST{membership: func(ctx context.Context, _ string) (DiscordMembership, error) {
		// The client reports a received 404 as a non-member without an error.
		return expiryAfterBudget(ctx, DiscordMembership{}, nil)
	}}
	flow := &DiscordV2{store: store, epoch: expiryEpoch, rest: rest, fences: make(map[string]struct{}), qualifiedTime: clock.sample}
	grant, err := flow.membership(context.Background(), expiryAccount)
	if err != nil || grant.mask != 0 {
		t.Fatalf("late non-member = mask %d err %v, want a definitive non-member", grant.mask, err)
	}
	requireExpiryRows(t, store, "discord.provider", "deny", "provider_unavailable", 0)
}
