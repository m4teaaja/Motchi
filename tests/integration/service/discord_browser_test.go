package service_test

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/tls"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

const (
	qaOrigin      = "https://motchi.example"
	qaPoll        = "/v2/sessions/discord"
	qaStart       = qaPoll + "/start"
	qaCallback    = qaPoll + "/callback"
	qaConfirm     = qaPoll + "/confirm"
	qaChallenge   = "/v2/device/challenges"
	qaAccount     = "123456789012345678"
	qaUsername    = `qa<&"'user`
	qaVerifier    = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	qaStartCode   = "0123456789AB"
	qaConfirmCode = "CDEFGHJKMNPQ"
	qaSecret      = "disposable-credential-A3"
	qaOAuthToken  = "opaque-oauth-token-A3"
	qaForm        = "application/x-www-form-urlencoded"
	qaTokenPath   = "/api/v10/oauth2/token"
)

var qaUTC = time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)
var renderedClaimToken = regexp.MustCompile(`name="claimToken" value="([A-Za-z0-9_-]{43})"`)

type browserClock struct {
	mu                 sync.Mutex
	utc, mono          int
	samples, regressAt int
	regressed          bool
	// jumpIn counts down the samples of the goroutine jumpBy; the last one reports
	// jumpUTC and jumpMono. Background samplers cannot consume the jump.
	jumpIn, jumpUTC, jumpMono int
	jumpBy                    string
}

func callerGoroutine() string {
	buf := make([]byte, 64)
	fields := strings.Fields(string(buf[:runtime.Stack(buf, false)]))
	if len(fields) < 2 {
		return ""
	}
	return fields[1]
}

func (c *browserClock) now() (time.Time, time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.samples++
	utc, mono := qaUTC.Add(time.Duration(c.utc)*time.Second), time.Duration(c.mono)*time.Second
	if c.jumpIn != 0 && callerGoroutine() == c.jumpBy {
		if c.jumpIn--; c.jumpIn == 0 {
			utc, mono = qaUTC.Add(time.Duration(c.jumpUTC)*time.Second), time.Duration(c.jumpMono)*time.Second
		}
	}
	if c.regressAt != 0 && c.samples == c.regressAt {
		c.regressed = true
		utc = utc.Add(-time.Second)
	}
	return utc, mono
}

// pastExpiryOnSample makes only the calling goroutine's n-th qualified sample from now report a time
// past the claim cutoff (120 seconds UTC and monotonic), so the sample taken for
// an allow row can land after expiry while the liveness sample before it does not.
func (c *browserClock) pastExpiryOnSample(n int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.jumpIn, c.jumpUTC, c.jumpMono, c.jumpBy = n, 121, 121, callerGoroutine()
}

func (c *browserClock) set(utc, mono *int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if utc != nil {
		c.utc = *utc
	}
	if mono != nil {
		c.mono = *mono
	}
}

func (c *browserClock) nowTime() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return qaUTC.Add(time.Duration(c.utc) * time.Second).UTC()
}

func (c *browserClock) regressOnSample(n int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.samples, c.regressAt, c.regressed = 0, n, false
}

func (c *browserClock) regressionFired() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.regressed
}

type providerAnswer struct{ outcome, account string }
type providerCall struct {
	value  string
	answer chan providerAnswer
}

type browserTest struct {
	t                                                    *testing.T
	cfg                                                  svc.Config
	clock                                                browserClock
	repo                                                 *repo
	discord                                              *discord
	flow                                                 *svc.DiscordV2
	server                                               *svc.Server
	handler                                              http.Handler
	transport                                            http.RoundTripper
	source                                               atomic.Int64
	tokenCalls, identityCalls, memberCalls, redirectHits atomic.Int32
	token, identity, membership                          chan providerCall
	gated                                                bool
	tokenOutcome                                         string
	identityOutcome, membershipOutcome                   string
	username                                             string
	events                                               chan svc.RequestEvent
}

type tokenTransport func(*http.Request) (*http.Response, error)

func (f tokenTransport) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

func newBrowserTest(t *testing.T, gated bool) *browserTest {
	t.Helper()
	values := map[string]string{
		"DISCORD_CLIENT_ID": qaAccount, "DISCORD_CLIENT_SECRET": qaSecret, "DISCORD_BOT_TOKEN": "qa-bot",
		"DISCORD_GUILD_ID": "9001", "DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2",
		"DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4", "DISCORD_REDIRECT_URI": qaOrigin + qaCallback,
		"MOTCHI_ENV": "development", "MOTCHI_PUBLIC_URL": qaOrigin, "MOTCHI_PROOF_ISSUER": "motchi.qa", "MOTCHI_PROOF_AUDIENCE": "motchi.startup.qa",
		"MOTCHI_V2_QA_REPOSITORY": "1",
		"POSTGRES_HOST":           "localhost", "POSTGRES_PORT": "5432", "POSTGRES_DB": "qa", "POSTGRES_USER": "qa", "POSTGRES_PASSWORD": "qa-db",
	}
	cfg, err := svc.LoadConfigFrom(func(name string) (string, bool) { v, ok := values[name]; return v, ok })
	if err != nil {
		t.Fatal(err)
	}
	h := &browserTest{t: t, cfg: cfg, gated: gated, repo: newRepo(&clock{now: qaUTC}), token: make(chan providerCall),
		identity: make(chan providerCall), membership: make(chan providerCall), username: qaUsername, events: make(chan svc.RequestEvent, 256)}
	h.discord = &discord{roles: map[string][]string{qaAccount: {"3"}, "987654321098765432": {"1"}}, members: map[string]bool{qaAccount: true, "987654321098765432": true}}
	h.discord.identify = func(ctx context.Context, token string) (svc.DiscordIdentity, error) {
		h.identityCalls.Add(1)
		if token != qaOAuthToken {
			t.Error("identity lookup did not receive the exchanged token")
			return svc.DiscordIdentity{}, svc.ErrUnauth
		}
		if !h.gated {
			switch h.identityOutcome {
			case "server_error", "rate_limited":
				return svc.DiscordIdentity{}, svc.ErrUnavailable
			case "timeout":
				return svc.DiscordIdentity{}, context.DeadlineExceeded
			case "transport_failure":
				return svc.DiscordIdentity{}, io.ErrUnexpectedEOF
			case "malformed_response":
				return svc.DiscordIdentity{UserID: qaAccount, Username: "bad\x00username"}, nil
			}
		}
		reply, err := h.provider(ctx, h.identity, token)
		if err != nil {
			return svc.DiscordIdentity{}, err
		}
		if reply.account == "" {
			reply.account = qaAccount
		}
		switch reply.outcome {
		case "server_error":
			return svc.DiscordIdentity{}, svc.ErrUnavailable
		case "rate_limited":
			return svc.DiscordIdentity{}, svc.ErrUnavailable
		case "malformed_response":
			return svc.DiscordIdentity{UserID: reply.account, Username: "bad\x00username"}, nil
		case "timeout":
			return svc.DiscordIdentity{}, context.DeadlineExceeded
		case "transport_failure":
			return svc.DiscordIdentity{}, io.ErrUnexpectedEOF
		case "truncated_body":
			return svc.DiscordIdentity{}, io.ErrUnexpectedEOF
		}
		return svc.DiscordIdentity{UserID: reply.account, Username: h.username}, nil
	}
	h.discord.check = func(ctx context.Context, id string) error {
		h.memberCalls.Add(1)
		if !h.gated {
			switch h.membershipOutcome {
			case "server_error", "rate_limited":
				return svc.ErrUnavailable
			case "timeout":
				return context.DeadlineExceeded
			case "transport_failure":
				return io.ErrUnexpectedEOF
			case "malformed_response":
				return svc.ErrUnauth
			}
		}
		reply, err := h.provider(ctx, h.membership, id)
		if err != nil {
			return err
		}
		switch reply.outcome {
		case "server_error":
			return svc.ErrUnavailable
		case "rate_limited":
			return svc.ErrUnavailable
		case "timeout":
			return context.DeadlineExceeded
		case "transport_failure":
			return io.ErrUnexpectedEOF
		case "malformed_response":
			return svc.ErrUnauth
		case "connection_reset":
			return syscall.ECONNRESET
		}
		return nil
	}
	upstream := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != qaTokenPath {
			h.redirectHits.Add(1)
			w.WriteHeader(418)
			return
		}
		if r.Method != http.MethodPost || r.Header.Get("Content-Type") != qaForm || r.Header.Get("Authorization") != "" || r.URL.RawQuery != "" || r.ParseForm() != nil ||
			len(r.PostForm) != 6 || r.PostForm.Get("client_id") != qaAccount || r.PostForm.Get("client_secret") != qaSecret ||
			r.PostForm.Get("grant_type") != "authorization_code" || r.PostForm.Get("redirect_uri") != qaOrigin+qaCallback ||
			r.PostForm.Get("code_verifier") != qaVerifier || r.PostForm.Get("code") == "" {
			t.Error("token request differed from the enrolled form")
			w.WriteHeader(400)
			return
		}
		switch r.Header.Get("X-QA-Outcome") {
		case "denied":
			w.WriteHeader(400)
		case "rate_limited":
			w.Header().Set("Retry-After", "999")
			w.WriteHeader(429)
			_, _ = io.WriteString(w, "ignored")
		case "server_error":
			w.WriteHeader(502)
			_, _ = io.WriteString(w, "ignored")
		case "refused_redirect":
			w.Header().Set("Location", "https://discord.com/credential-redirect-A3")
			w.WriteHeader(302)
		case "malformed_redirect":
			w.Header().Set("Location", "https://discord.com/%ZZ")
			w.WriteHeader(307)
		case "truncated_body":
			w.Header().Set("Content-Length", "99")
			_, _ = io.WriteString(w, `{"access_token":`)
		case "malformed_response":
			_, _ = io.WriteString(w, `{"access_token":"a","access_token":"b","token_type":"Bearer"}`)
		default:
			_, _ = fmt.Fprintf(w, `{"access_token":%q,"token_type":"Bearer","scope":"identify"}`, qaOAuthToken)
		}
	}))
	t.Cleanup(upstream.Close)
	local, _ := url.Parse(upstream.URL)
	trust := upstream.Client().Transport.(*http.Transport).Clone()
	trust.DisableKeepAlives = true
	t.Cleanup(trust.CloseIdleConnections)
	noTrust := &http.Transport{DisableKeepAlives: true, TLSClientConfig: trust.TLSClientConfig.Clone()}
	noTrust.TLSClientConfig.ServerName = "discord.com" // A valid loopback cert for the wrong host.
	t.Cleanup(noTrust.CloseIdleConnections)
	h.transport = tokenTransport(func(r *http.Request) (*http.Response, error) {
		if r.URL.Scheme != "https" || r.URL.Host != "discord.com" || r.URL.RawQuery != "" {
			t.Error("unenrolled provider URL")
			return nil, svc.ErrUnavailable
		}
		clone := r.Clone(r.Context())
		clone.URL.Host = local.Host
		if r.URL.Path != qaTokenPath {
			return trust.RoundTrip(clone)
		}
		h.tokenCalls.Add(1)
		body, err := io.ReadAll(r.Body)
		_ = r.Body.Close()
		if err != nil {
			return nil, err
		}
		defer clear(body)
		form, err := url.ParseQuery(string(body))
		if err != nil {
			return nil, err
		}
		clone.Body = io.NopCloser(bytes.NewReader(body))
		reply, err := h.provider(r.Context(), h.token, form.Get("code"))
		if err != nil {
			return nil, err
		}
		if !h.gated {
			reply.outcome = h.tokenOutcome
		}
		switch reply.outcome {
		case "timeout":
			return nil, context.DeadlineExceeded
		case "dns_failure":
			return nil, &net.DNSError{Err: qaSecret, Name: "discord.com"}
		case "tls_failure":
			return noTrust.RoundTrip(clone)
		case "connection_reset":
			return nil, syscall.ECONNRESET
		}
		clone.Header.Set("X-QA-Outcome", reply.outcome)
		return trust.RoundTrip(clone)
	})
	h.start()
	t.Cleanup(func() { _ = h.flow.Close(context.Background()) })
	return h
}

func (h *browserTest) start() {
	h.t.Helper()
	flow, err := svc.NewDiscordV2QA(h.cfg, h.repo, h.discord, h.transport, h.clock.now)
	if err != nil {
		h.t.Fatal(err)
	}
	h.flow = flow
	h.server = &svc.Server{Identity: &svc.IdentityService{Repo: h.repo, Discord: h.discord, Config: svc.IdentityConfig{
		Roles: svc.RoleIDs{Customer: "1", BetaTester: "2", Developer: "3", Admin: "4"}, HWIDHMACKey: make([]byte, 32)}},
		DiscordV2: flow, Repo: h.repo,
		SupportVerifier: &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true, qaOther: true, "18446744073709551615": true}},
		Config:          svc.ServerConfig{Telemetry: h.events, V2BindingKey: make([]byte, 32), V2QA: true}}
}

func (h *browserTest) provider(ctx context.Context, ch chan providerCall, value string) (providerAnswer, error) {
	if !h.gated {
		return providerAnswer{}, nil
	}
	call := providerCall{value: value, answer: make(chan providerAnswer, 1)}
	select {
	case ch <- call:
	case <-ctx.Done():
		return providerAnswer{}, ctx.Err()
	}
	select {
	case answer := <-call.answer:
		return answer, nil
	case <-ctx.Done():
		return providerAnswer{}, ctx.Err()
	}
}

func (h *browserTest) req(method, path, body, cookie string, customize func(*http.Request)) (*http.Request, *httptest.ResponseRecorder) {
	r := httptest.NewRequest(method, path, strings.NewReader(body))
	r.Host = "motchi.example"
	r.TLS = &tls.ConnectionState{}
	r.RemoteAddr = fmt.Sprintf("192.0.2.%d:12345", h.source.Add(1))
	if method == http.MethodPost {
		r.Header.Set("Content-Type", "application/json")
		if path == qaStart || path == qaConfirm {
			r.Header.Set("Content-Type", qaForm)
			r.Header.Set("Origin", qaOrigin)
		}
	}
	if cookie != "" {
		r.Header.Set("Cookie", cookie)
	}
	if customize != nil {
		customize(r)
	}
	return r, httptest.NewRecorder()
}

func (h *browserTest) request(method, path, body, cookie string, customize ...func(*http.Request)) *httptest.ResponseRecorder {
	var change func(*http.Request)
	if len(customize) > 0 {
		change = customize[0]
	}
	r, w := h.req(method, path, body, cookie, change)
	handler := h.handler
	if handler == nil {
		handler = h.server.QAHandler()
	}
	handler.ServeHTTP(w, r)
	return w
}

type testClaim struct {
	ID                                      string `json:"challengeId"`
	Nonce                                   string `json:"challenge"`
	State                                   string `json:"state"`
	Expiry                                  string `json:"expiresAt"`
	key                                     ed25519.PrivateKey
	verifier, start, confirm, cookie, token string
}

func b64(b []byte) string       { return base64.RawURLEncoding.EncodeToString(b) }
func sha64(s string) string     { hash := sha256.Sum256([]byte(s)); return b64(hash[:]) }
func jsonText(value any) string { b, _ := json.Marshal(value); return string(b) }

func (h *browserTest) create(start, confirm string) *testClaim {
	return h.createWithVerifier(start, confirm, qaVerifier)
}

func (h *browserTest) createWithVerifier(start, confirm, verifier string) *testClaim {
	h.t.Helper()
	seed := sha256.Sum256([]byte("A3 disposable test device"))
	key := ed25519.NewKeyFromSeed(seed[:])
	w := h.request("POST", qaChallenge, jsonText(map[string]string{"operation": "discord", "devicePublicKey": b64(key.Public().(ed25519.PublicKey)),
		"pkceChallenge": sha64(verifier), "browserStartCommitment": sha64("MOTCHI-DISCORD-START-V2:" + start), "browserConfirmCommitment": sha64("MOTCHI-DISCORD-CONFIRM-V2:" + confirm)}), "")
	h.check(w, 201)
	c := &testClaim{key: key, verifier: verifier, start: start, confirm: confirm}
	if err := json.Unmarshal(w.Body.Bytes(), c); err != nil || len(c.ID) != 22 || len(c.Nonce) != 43 || len(c.State) != 43 {
		h.t.Fatal("malformed challenge response")
	}
	return c
}

func (h *browserTest) proof(c *testClaim, remember *bool, bad bool) map[string]any {
	pkce := sha256.Sum256([]byte(c.verifier))
	public := c.key.Public().(ed25519.PublicKey)
	id, _ := base64.RawURLEncoding.DecodeString(c.ID)
	nonce, _ := base64.RawURLEncoding.DecodeString(c.Nonce)
	state, _ := base64.RawURLEncoding.DecodeString(c.State)
	var transcript []byte
	for _, field := range [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(h.cfg.ProofIssuer), []byte(h.cfg.ProofAudience), []byte("discord"), id, nonce, state, []byte(c.Expiry), public, pkce[:]} {
		transcript = binary.BigEndian.AppendUint16(transcript, uint16(len(field)))
		transcript = append(transcript, field...)
	}
	proof := ed25519.Sign(c.key, transcript)
	if bad {
		proof[0] ^= 1
	}
	out := map[string]any{"pkceVerifier": c.verifier, "challengeId": c.ID, "state": c.State, "deviceProof": b64(proof), "devicePublicKey": b64(public), "hwidSignal": "qa-disposable-hwid"}
	if remember != nil {
		out["remember"] = *remember
	}
	return out
}

func (h *browserTest) check(w *httptest.ResponseRecorder, status int) {
	h.t.Helper()
	if w.Code != status {
		h.t.Fatalf("status %d, want %d (body length %d)", w.Code, status, w.Body.Len())
	}
	if id := w.Header().Get("X-Request-ID"); len(id) != 32 || strings.Trim(id, "0123456789abcdef") != "" || w.Header().Get("Cache-Control") != "no-store" || w.Header().Get("X-Content-Type-Options") != "nosniff" {
		h.t.Fatal("missing common response headers")
	}
	if status == 202 && (w.Header().Get("Retry-After") != "10" || w.Header().Get("Content-Type") != "" || w.Header().Get("Location") != "" || w.Body.Len() != 0) {
		h.t.Fatal("pending shape differs from golden")
	}
	if status == 303 || status == 204 {
		if w.Body.Len() != 0 || w.Header().Get("Referrer-Policy") != "no-referrer" || w.Header().Get("Content-Type") != "" {
			h.t.Fatal("browser redirect/decision leaked content or referrer")
		}
	}
	if status == 401 {
		var errBody map[string]string
		if w.Header().Get("WWW-Authenticate") != "" || w.Header().Get("Retry-After") != "" || json.Unmarshal(w.Body.Bytes(), &errBody) != nil ||
			len(errBody) != 2 || errBody["error"] != "authentication_failed" || errBody["requestId"] != w.Header().Get("X-Request-ID") {
			h.t.Fatal("unexpected auth denial wire shape")
		}
	}
}

func (h *browserTest) bind(c *testClaim, code string, want int) *httptest.ResponseRecorder {
	h.t.Helper()
	w := h.request("POST", qaStart, "code="+code, "")
	h.check(w, want)
	if want != 303 {
		return w
	}
	loc, err := url.Parse(w.Header().Get("Location"))
	if err != nil || loc.Scheme != "https" || loc.Host != "discord.com" || loc.Path != "/oauth2/authorize" || loc.Fragment != "" {
		h.t.Fatal("start redirect target changed")
	}
	params := loc.Query()
	wantParams := url.Values{"client_id": {qaAccount}, "code_challenge": {sha64(c.verifier)}, "code_challenge_method": {"S256"}, "state": {c.State}, "scope": {"identify"}, "response_type": {"code"}, "redirect_uri": {qaOrigin + qaCallback}}
	if params.Encode() != wantParams.Encode() {
		h.t.Fatal("start redirect is not the exact S256 request")
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 1 || cookies[0].Name != "__Host-motchi-discord" || !cookies[0].Secure || !cookies[0].HttpOnly || cookies[0].SameSite != http.SameSiteLaxMode || cookies[0].Path != "/" || cookies[0].Domain != "" || cookies[0].MaxAge < 1 || cookies[0].MaxAge > 120 {
		h.t.Fatal("incorrect browser cookie scope")
	}
	c.cookie, _, _ = strings.Cut(w.Header().Get("Set-Cookie"), ";")
	return w
}

func callbackTarget(state, code, denial string) string {
	q := url.Values{"state": {state}, "iss": {"https://discord.com"}}
	if denial != "" {
		q.Set("error", denial)
	} else {
		q.Set("code", code)
	}
	return qaCallback + "?" + q.Encode()
}

func (h *browserTest) callback(c *testClaim, code, cookie string) {
	h.t.Helper()
	w := h.request("GET", callbackTarget(c.State, code, ""), "", cookie)
	h.check(w, 303)
	if w.Header().Get("Location") != qaCallback {
		h.t.Fatal("callback did not strip the query")
	}
}

func (h *browserTest) available() *testClaim {
	h.t.Helper()
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, 303)
	h.callback(c, "first", c.cookie)
	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), 200)
	return c
}

func (h *browserTest) approved(remember *bool) *testClaim {
	h.t.Helper()
	c := h.available()
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, remember, false)), ""), 202)
	c.token = h.view(c.cookie, qaAccount)
	h.check(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie), 204)
	return c
}

func (h *browserTest) view(cookie, account string) string {
	h.t.Helper()
	w := h.request("GET", qaCallback, "", cookie)
	h.check(w, 200)
	match := renderedClaimToken.FindStringSubmatch(w.Body.String())
	if account == "" {
		if len(match) != 0 {
			h.t.Fatal("approval token outside a live bound view")
		}
		return ""
	}
	if len(match) != 2 || !strings.Contains(w.Body.String(), "Discord ID "+account) {
		h.t.Fatal("missing verified account or decision token")
	}
	return match[1]
}

func loadBrowserGolden[T any](t *testing.T, name string) T {
	t.Helper()
	var out T
	b, err := os.ReadFile("../../../contracts/http/fixtures/v2/" + name + ".json")
	if err != nil {
		t.Fatal(err)
	}
	if err = json.Unmarshal(b, &out); err != nil {
		t.Fatal(err)
	}
	return out
}

func receiveBrowser[T any](t *testing.T, c <-chan T) T {
	t.Helper()
	select {
	case v := <-c:
		return v
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for handler or provider phase")
		var zero T
		return zero
	}
}

type browserStep struct {
	Event, Phase, Browser, Code, Error, LocalCode, Claim, ClaimedCode, ProviderOutcome string
	Account, ClaimToken, ShownAccount, ShownClaimToken, BoundAccount, IssuedAccount    string
	Status, RetryAfter                                                                 int
	UTC, Mono                                                                          *int
	WrongState, BadProof, UseCurrentCookie                                             bool
}

func TestDiscordBrowserLifecycleGoldens(t *testing.T) {
	f := loadBrowserGolden[struct {
		Callbacks []struct {
			Name  string
			Steps []browserStep
		}
	}](t, "proofs")
	if len(f.Callbacks) != 35 {
		t.Fatal("unexpected lifecycle corpus size")
	}
	for _, v := range f.Callbacks {
		t.Run(v.Name, func(t *testing.T) { replayBrowserLifecycle(t, v.Steps) })
	}
}

func TestDiscordBrowserStartAuditAndRollback(t *testing.T) {
	golden := loadBrowserGolden[struct {
		AllowEvent   struct{ Action, Outcome, Reason string }
		ReplayDenial struct{ Action, Outcome, Reason string }
	}](t, "discord-start-binding-v1")
	t.Run("successful start is audited once and replay is denied", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		start := h.bind(claim, qaStartCode, http.StatusSeeOther)
		h.repo.mu.Lock()
		bound := h.repo.browser[claim.ID]
		audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		claimDigest := sha256.Sum256([]byte(claim.ID))
		claimIdentity := fmt.Sprintf("%x", claimDigest[:16])
		if bound.Phase != svc.DiscordBound || bound.Browser == ([32]byte{}) || len(audits) != 1 ||
			audits[0].Action != golden.AllowEvent.Action || audits[0].Outcome != golden.AllowEvent.Outcome || audits[0].Reason != golden.AllowEvent.Reason ||
			audits[0].RequestID != start.Header().Get("X-Request-ID") || audits[0].Actor != claimIdentity || audits[0].Subject != claimIdentity {
			t.Fatal("successful browser binding was not committed with its request-correlated audit")
		}

		replay := h.bind(claim, qaStartCode, http.StatusUnauthorized)
		h.repo.mu.Lock()
		audits = append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		if len(audits) != 2 || audits[0].Outcome != golden.AllowEvent.Outcome || audits[1].Action != golden.ReplayDenial.Action ||
			audits[1].Outcome != golden.ReplayDenial.Outcome || audits[1].Reason != golden.ReplayDenial.Reason ||
			audits[1].RequestID != replay.Header().Get("X-Request-ID") {
			t.Fatal("browser start replay did not retain the existing denial audit")
		}
	})

	t.Run("subsecond live start does not stage an audit", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		h.repo.mu.Lock()
		stored := h.repo.browser[claim.ID]
		stored.MonoUntil = 500 * time.Millisecond
		h.repo.browser[claim.ID] = stored
		h.repo.mu.Unlock()
		h.bind(claim, qaStartCode, http.StatusUnauthorized)
		h.repo.mu.Lock()
		defer h.repo.mu.Unlock()
		if len(h.repo.browserLog) != 0 || h.repo.browser[claim.ID].Phase != svc.DiscordUnbound {
			t.Fatal("subsecond live browser start mutated or audited an unbound claim")
		}
	})

	t.Run("recognized expired start is denied and audited", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		expired := 121
		h.clock.set(&expired, &expired)
		w := h.bind(claim, qaStartCode, http.StatusUnauthorized)
		if w.Header().Get("Location") != "" || w.Header().Get("Set-Cookie") != "" {
			t.Fatal("expired browser start returned redirect or cookie headers")
		}
		h.repo.mu.Lock()
		stored := h.repo.browser[claim.ID]
		audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		claimDigest := sha256.Sum256([]byte(claim.ID))
		claimIdentity := fmt.Sprintf("%x", claimDigest[:16])
		if stored.Phase != svc.DiscordTerminal || len(audits) != 1 ||
			audits[0].Action != "discord.start" || audits[0].Outcome != "deny" || audits[0].Reason != "spent_or_expired" ||
			audits[0].RequestID != w.Header().Get("X-Request-ID") || audits[0].Actor != claimIdentity || audits[0].Subject != claimIdentity {
			t.Fatal("recognized expired browser start did not terminate the claim with its existing denial audit")
		}
	})

	t.Run("audit commit failure leaves the claim unbound", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		h.repo.setAuditUnavailable(t, true)
		w := h.request(http.MethodPost, qaStart, "code="+qaStartCode, "")
		h.check(w, http.StatusServiceUnavailable)
		if w.Header().Get("Location") != "" || w.Header().Get("Set-Cookie") != "" {
			t.Fatal("failed browser audit returned redirect or cookie headers")
		}
		h.repo.mu.Lock()
		bound := h.repo.browser[claim.ID]
		auditCount := len(h.repo.browserLog)
		h.repo.mu.Unlock()
		if bound.Phase != svc.DiscordUnbound || bound.Browser != ([32]byte{}) || auditCount != 0 {
			t.Fatal("failed browser audit committed the claim or audit event")
		}
	})
}

func TestDiscordBrowserStartClockRegressionDoesNotBind(t *testing.T) {
	for sample := 1; sample <= 3; sample++ {
		t.Run(fmt.Sprintf("sample_%d", sample), func(t *testing.T) {
			h := newBrowserTest(t, false)
			claim := h.create(qaStartCode, qaConfirmCode)
			// Exercise positions that the current binding path samples and the former third sample.
			h.clock.regressOnSample(sample)
			w := h.request(http.MethodPost, qaStart, "code="+qaStartCode, "")
			regressionFired := h.clock.regressionFired()
			h.repo.mu.Lock()
			bound := h.repo.browser[claim.ID]
			audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
			h.repo.mu.Unlock()
			if sample <= 2 && !regressionFired {
				t.Fatal("clock regression was not sampled at an expected binding sample position")
			}
			if regressionFired {
				if w.Code == http.StatusSeeOther {
					t.Fatal("clock regression returned a browser redirect")
				}
				if w.Header().Get("Location") != "" || w.Header().Get("Set-Cookie") != "" {
					t.Fatal("failed browser time sample returned redirect or cookie headers")
				}
				if bound.Phase == svc.DiscordBound || bound.Browser != ([32]byte{}) {
					t.Fatal("failed browser time sample committed the binding")
				}
				for _, audit := range audits {
					if audit.Action == "discord.start" && audit.Outcome == "allow" {
						t.Fatal("failed browser time sample committed an allow audit")
					}
				}
				return
			}
			if w.Code != http.StatusSeeOther {
				t.Fatalf("unsampled clock regression returned status %d, want 303", w.Code)
			}
			allowAudits := 0
			for _, audit := range audits {
				if audit.Action == "discord.start" && audit.Outcome == "allow" {
					allowAudits++
				}
			}
			if allowAudits != 1 {
				t.Fatalf("normal browser start recorded %d allow audits, want 1", allowAudits)
			}
		})
	}
}

func TestDiscordBrowserCallbackStagesAudit(t *testing.T) {
	golden := loadBrowserGolden[struct {
		AllowEvent   struct{ Action, Outcome, Reason string }
		ReplayDenial struct{ Action, Outcome, Reason string }
	}](t, "discord-callback-staging-v1")
	t.Run("success stages code and exactly one correlated allow", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		h.bind(claim, qaStartCode, http.StatusSeeOther)
		h.repo.mu.Lock()
		acceptedBefore := h.repo.v2Floor
		h.repo.mu.Unlock()
		h.clock.mu.Lock()
		samplesBefore := h.clock.samples
		h.clock.mu.Unlock()
		callback := h.request(http.MethodGet, callbackTarget(claim.State, "oauth-code-never-audited", ""), "", claim.cookie)
		h.check(callback, http.StatusSeeOther)
		h.repo.mu.Lock()
		stored := h.repo.browser[claim.ID]
		audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		acceptedAfter := h.repo.v2Floor
		h.repo.mu.Unlock()
		h.clock.mu.Lock()
		samplesAfter := h.clock.samples
		h.clock.mu.Unlock()
		digest := sha256.Sum256([]byte(claim.ID))
		subject := fmt.Sprintf("%x", digest[:16])
		if stored.Phase != svc.DiscordStaged || stored.Code != "oauth-code-never-audited" || len(audits) != 2 {
			t.Fatal("valid callback did not stage its code and one callback audit")
		}
		event := audits[1]
		if event.Action != golden.AllowEvent.Action || event.Outcome != golden.AllowEvent.Outcome || event.Reason != golden.AllowEvent.Reason ||
			event.Actor != subject || event.Subject != subject || event.RequestID != callback.Header().Get("X-Request-ID") || !event.At.Equal(qaUTC) ||
			strings.Contains(fmt.Sprint(event), stored.Code) {
			t.Fatal("callback allow audit tuple, timestamp or code secrecy differs from the golden")
		}
		if !acceptedAfter.Equal(acceptedBefore) {
			t.Fatal("callback staging advanced accepted time")
		}
		if samplesAfter != samplesBefore+1 {
			t.Fatalf("valid callback took %d qualified time samples, want exactly one", samplesAfter-samplesBefore)
		}
		before := len(audits)
		w := h.request(http.MethodGet, callbackTarget(claim.State, "replayed-code", ""), "", claim.cookie)
		h.check(w, http.StatusSeeOther)
		h.repo.mu.Lock()
		stored = h.repo.browser[claim.ID]
		audits = append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		if stored.Phase != svc.DiscordStaged || stored.Code != "oauth-code-never-audited" || len(audits) != before+1 ||
			audits[before].Action != golden.ReplayDenial.Action || audits[before].Outcome != golden.ReplayDenial.Outcome ||
			audits[before].Reason != golden.ReplayDenial.Reason || audits[before].RequestID != w.Header().Get("X-Request-ID") {
			t.Fatal("callback replay changed staged code or altered its existing denial audit")
		}
	})
	t.Run("sample failure terminates with existing denial", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		h.bind(claim, qaStartCode, http.StatusSeeOther)
		h.clock.regressOnSample(1)
		w := h.request(http.MethodGet, callbackTarget(claim.State, "oauth-code-never-audited", ""), "", claim.cookie)
		h.check(w, http.StatusSeeOther)
		if w.Header().Get("Location") != qaCallback {
			t.Fatal("failed callback time sample did not strip the query")
		}
		h.repo.mu.Lock()
		stored := h.repo.browser[claim.ID]
		audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		if !h.clock.regressionFired() || stored.Phase != svc.DiscordTerminal || stored.Code != "" || stored.Browser != ([32]byte{}) ||
			stored.Confirm != ([32]byte{}) || len(audits) != 2 || audits[1].Action != golden.ReplayDenial.Action ||
			audits[1].Outcome != golden.ReplayDenial.Outcome || audits[1].Reason != golden.ReplayDenial.Reason ||
			audits[1].RequestID != w.Header().Get("X-Request-ID") {
			t.Fatal("failed callback time sample did not terminate with exactly one correlated existing denial")
		}
	})
	for _, cutoff := range []struct {
		name      string
		utc, mono int
	}{
		{name: "UTC cutoff", utc: 120, mono: 119},
		{name: "monotonic cutoff", utc: 119, mono: 120},
	} {
		t.Run("expiry boundary "+cutoff.name, func(t *testing.T) {
			h := newBrowserTest(t, false)
			claim := h.create(qaStartCode, qaConfirmCode)
			h.bind(claim, qaStartCode, http.StatusSeeOther)
			h.clock.set(&cutoff.utc, &cutoff.mono)
			w := h.request(http.MethodGet, callbackTarget(claim.State, "oauth-code-never-audited", ""), "", claim.cookie)
			h.check(w, http.StatusSeeOther)
			h.repo.mu.Lock()
			stored := h.repo.browser[claim.ID]
			audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
			h.repo.mu.Unlock()
			if stored.Phase != svc.DiscordTerminal || stored.Code != "" || stored.Identity != (svc.DiscordIdentity{}) || stored.Browser != ([32]byte{}) || len(audits) != 2 ||
				audits[1].Action != golden.ReplayDenial.Action || audits[1].Outcome != golden.ReplayDenial.Outcome ||
				audits[1].Reason != golden.ReplayDenial.Reason || audits[1].RequestID != w.Header().Get("X-Request-ID") {
				t.Fatalf("%s did not independently expire, terminate and audit the claim", cutoff.name)
			}
		})
	}
	t.Run("audit failure rolls back staged code and phase", func(t *testing.T) {
		h := newBrowserTest(t, false)
		claim := h.create(qaStartCode, qaConfirmCode)
		h.bind(claim, qaStartCode, http.StatusSeeOther)
		h.repo.setAuditUnavailable(t, true)
		h.clock.mu.Lock()
		samplesBefore := h.clock.samples
		h.clock.mu.Unlock()
		w := h.request(http.MethodGet, callbackTarget(claim.State, "oauth-code-never-audited", ""), "", claim.cookie)
		h.check(w, http.StatusServiceUnavailable)
		h.repo.mu.Lock()
		stored := h.repo.browser[claim.ID]
		audits := append([]svc.DiscordAudit(nil), h.repo.browserLog...)
		h.repo.mu.Unlock()
		h.clock.mu.Lock()
		samplesAfter := h.clock.samples
		h.clock.mu.Unlock()
		if stored.Phase != svc.DiscordBound || stored.Code != "" || len(audits) != 1 || h.clock.regressionFired() || samplesAfter != samplesBefore+1 {
			t.Fatal("audit failure after the single valid callback sample retained the code or committed the staged phase")
		}
	})
}

func replayBrowserLifecycle(t *testing.T, steps []browserStep) *browserTest {
	h := newBrowserTest(t, true)
	claims := map[string]*testClaim{}
	cookies, tokens := map[string]string{}, map[string]string{}
	var currentCookie string
	var pending <-chan *httptest.ResponseRecorder
	var call providerCall
	for i, step := range steps {
		h.clock.set(step.UTC, step.Mono)
		c := claims[step.Claim]
		if c == nil && step.Event == "bind" {
			start, confirm := qaStartCode, qaConfirmCode
			if step.Claim == "newer" {
				start, confirm = "23456789ABCD", "DEFGHJKMNPQR"
			}
			c = h.create(start, confirm)
			claims[step.Claim] = c
		}
		cookie := cookies[step.Browser]
		if step.UseCurrentCookie {
			cookie = currentCookie
		}
		var w *httptest.ResponseRecorder
		switch step.Event {
		case "bind":
			w = h.bind(c, step.LocalCode, step.Status)
			if step.Status == 303 {
				cookies[step.Browser], currentCookie = c.cookie, c.cookie
			}
		case "callback":
			state := c.State
			if step.WrongState {
				state = sha64("wrong-state")
			}
			w = h.request("GET", callbackTarget(state, step.Code, step.Error), "", cookie)
			if w.Header().Get("Location") != qaCallback {
				t.Fatalf("step %d callback query leaked", i)
			}
		case "confirm":
			w = h.request("POST", qaConfirm, "code="+step.LocalCode, cookie)
		case "poll":
			body := jsonText(h.proof(c, nil, step.BadProof))
			if step.Status != 0 {
				w = h.request("POST", qaPoll, body, "")
				break
			}
			done := make(chan *httptest.ResponseRecorder, 1)
			r, w := h.req("POST", qaPoll, body, "", nil)
			server := h.server
			go func() { server.QAHandler().ServeHTTP(w, r); done <- w }()
			pending = done
			if step.Phase == "claimed" {
				call = receiveBrowser(t, h.token)
				if call.value != step.ClaimedCode {
					t.Fatalf("step %d first callback did not win", i)
				}
			} else {
				call = receiveBrowser(t, h.membership)
				if call.value == "" {
					t.Fatal("membership began without a verified account")
				}
			}
		case "redeem":
			call.answer <- providerAnswer{outcome: step.ProviderOutcome}
			if step.Status != 0 {
				w = receiveBrowser(t, pending)
				pending = nil
			} else {
				call = receiveBrowser(t, h.identity)
			}
		case "identify":
			call.answer <- providerAnswer{outcome: step.ProviderOutcome, account: step.Account}
			w = receiveBrowser(t, pending)
			pending = nil
			if step.Status == 202 {
				c.token = h.view(c.cookie, step.Account)
				tokens[step.ClaimToken] = c.token
			}
		case "view":
			if got := h.view(cookie, step.ShownAccount); got != tokens[step.ShownClaimToken] {
				t.Fatal("stable decision token mismatch")
			}
		case "approve", "reject":
			token := tokens[step.ClaimToken]
			if token == "" {
				token = step.ClaimToken
			}
			w = h.request("POST", qaConfirm, "claimToken="+token+"&"+step.Event+"="+step.Account, cookie)
			if step.Status == 204 {
				if w.Header().Get("Set-Cookie") != "__Host-motchi-discord=; Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age=0" {
					t.Fatal("decision did not clear binding")
				}
				if step.UseCurrentCookie {
					currentCookie = ""
				}
			} else if w.Header().Get("Set-Cookie") != "" {
				t.Fatal("invalid decision changed cookie")
			}
		case "finish":
			if pending == nil {
				if step.Status != 401 {
					t.Fatal("golden finish without issuance request")
				}
				if h.memberCalls.Load() != 0 {
					t.Fatal("issuance started without approval")
				}
				break // Negative model probe: no issuance request could start.
			}
			call.answer <- providerAnswer{outcome: step.ProviderOutcome}
			w = receiveBrowser(t, pending)
			pending = nil
		case "restart":
			if err := h.flow.Close(context.Background()); err != nil {
				t.Fatal(err)
			}
			h.start()
		case "tick":
			stopped := make(chan *httptest.ResponseRecorder, 1)
			stopped <- receiveBrowser(t, pending)
			pending = stopped
		default:
			t.Fatalf("unhandled golden step %q", step.Event)
		}
		if w != nil {
			if w.Code != step.Status {
				t.Logf("step %d %s (%s)", i, step.Event, step.Phase)
			}
			h.check(w, step.Status)
			if step.RetryAfter != 0 && w.Header().Get("Retry-After") != strconv.Itoa(step.RetryAfter) {
				t.Fatal("provider retry hint mismatch")
			}
			if step.Status == 201 {
				h.issued(w, c, step.IssuedAccount, false)
			}
		}
		if c != nil && step.Phase != "" {
			h.phase(c, step.Phase)
		}
	}
	return h
}

func TestDiscordProviderOutagesTerminalizeWithExactHint(t *testing.T) {
	base := []browserStep{
		{Event: "bind", Claim: "outage", Browser: "outage", LocalCode: qaStartCode, Status: 303},
		{Event: "callback", Claim: "outage", Browser: "outage", Code: "first", Status: 303},
		{Event: "confirm", Claim: "outage", Browser: "outage", LocalCode: qaConfirmCode, Status: 200},
		{Event: "poll", Claim: "outage", Status: 0, Phase: "claimed", ClaimedCode: "first"},
	}
	assertRow := func(t *testing.T, h *browserTest) {
		t.Helper()
		rows := h.confirmRows("discord.provider", "deny", "provider_unavailable")
		if len(rows) != 1 || rows[0].RequestID == "" {
			t.Fatalf("provider outage rows = %+v, want one correlated terminal denial", rows)
		}
	}
	t.Run("redemption", func(t *testing.T) {
		steps := append(append([]browserStep(nil), base...), browserStep{Event: "redeem", Claim: "outage", ProviderOutcome: "server_error", Status: 503, RetryAfter: 10, Phase: "spent"})
		assertRow(t, replayBrowserLifecycle(t, steps))
	})
	t.Run("identity", func(t *testing.T) {
		steps := append(append([]browserStep(nil), base...), browserStep{Event: "redeem", Claim: "outage", Status: 0}, browserStep{Event: "identify", Claim: "outage", ProviderOutcome: "server_error", Status: 503, RetryAfter: 10, Phase: "spent"})
		assertRow(t, replayBrowserLifecycle(t, steps))
	})
	t.Run("membership", func(t *testing.T) {
		steps := append(append([]browserStep(nil), base...),
			browserStep{Event: "redeem", Claim: "outage", Status: 0},
			browserStep{Event: "identify", Claim: "outage", Status: 202, Account: qaAccount, ClaimToken: "outage-decision", Phase: "awaiting_approval"},
			browserStep{Event: "approve", Claim: "outage", Browser: "outage", ClaimToken: "outage-decision", Account: qaAccount, Status: 204},
			browserStep{Event: "poll", Claim: "outage", Status: 0, Phase: "issuing"},
			browserStep{Event: "finish", Claim: "outage", ProviderOutcome: "server_error", Status: 503, RetryAfter: 10, Phase: "spent"})
		assertRow(t, replayBrowserLifecycle(t, steps))
	})
}

func TestDiscordProviderTerminalAuditRefusalReturnsGeneric(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.available()
	h.tokenOutcome = "server_error"
	h.repo.refuseAuditAction = "discord.provider"
	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	h.requireNotReady(w)
	if got := w.Header().Get("Retry-After"); got != "1" {
		t.Fatalf("refused terminal audit Retry-After = %q, want exact generic value 1", got)
	}
	if rows := h.confirmRows("discord.provider", "deny", "provider_unavailable"); len(rows) != 0 {
		t.Fatalf("refused terminal audit committed rows: %+v", rows)
	}
	if rows := h.confirmRows("discord.cleanup", "deny", "exchange_processing"); len(rows) != 0 {
		t.Fatalf("uncommitted provider transition ran a second cleanup write: %+v", rows)
	}
	h.phase(c, "claimed") // A proven rollback leaves admission and the claim phase unchanged.
}

func TestDiscordMalformedProviderResponsesAreAuthenticationFailures(t *testing.T) {
	for _, operation := range []string{"redemption", "identity", "membership"} {
		t.Run(operation, func(t *testing.T) {
			h := newBrowserTest(t, false)
			var c *testClaim
			if operation == "membership" {
				c = h.approved(nil)
			} else {
				c = h.available()
			}
			switch operation {
			case "redemption":
				h.tokenOutcome = "malformed_response"
			case "identity":
				h.identityOutcome = "malformed_response"
			case "membership":
				h.membershipOutcome = "malformed_response"
			}
			w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
			h.check(w, http.StatusUnauthorized)
			if got := w.Header().Get("Retry-After"); got != "" {
				t.Fatalf("malformed %s response Retry-After = %q, want absent", operation, got)
			}
			if rows := h.confirmRows("discord.provider", "deny", "provider_unavailable"); len(rows) != 0 {
				t.Fatalf("malformed %s response committed outage rows: %+v", operation, rows)
			}
			h.phase(c, "denied")
		})
	}
}

func TestDiscordProviderOutageExpiryEqualityTakesPrecedence(t *testing.T) {
	for _, boundary := range []struct {
		name      string
		utc, mono *int
	}{{name: "utc", utc: intPointer(120)}, {name: "monotonic", mono: intPointer(120)}} {
		t.Run(boundary.name, func(t *testing.T) {
			steps := []browserStep{
				{Event: "bind", Claim: "expiry", Browser: "expiry", LocalCode: qaStartCode, Status: 303},
				{Event: "callback", Claim: "expiry", Browser: "expiry", Code: "first", Status: 303},
				{Event: "confirm", Claim: "expiry", Browser: "expiry", LocalCode: qaConfirmCode, Status: 200},
				{Event: "poll", Claim: "expiry", Status: 0, Phase: "claimed", ClaimedCode: "first"},
				{Event: "redeem", Claim: "expiry", ProviderOutcome: "server_error", Status: 401, Phase: "spent", UTC: boundary.utc, Mono: boundary.mono},
			}
			h := replayBrowserLifecycle(t, steps)
			if rows := h.confirmRows("discord.provider", "deny", "provider_unavailable"); len(rows) != 0 {
				t.Fatalf("expiry equality emitted provider outage rows: %+v", rows)
			}
			if rows := h.confirmRows("discord.cleanup", "deny", "expired"); len(rows) != 1 {
				t.Fatalf("expiry equality cleanup rows = %+v, want one audited cleanup", rows)
			}
		})
	}
}

func intPointer(n int) *int { return &n }

func (h *browserTest) phase(c *testClaim, phase string) {
	h.t.Helper()
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	claim := h.repo.browser[c.ID]
	switch phase {
	case "denied", "spent", "expired":
		if claim.Phase != svc.DiscordTerminal || claim.Code != "" || claim.Identity != (svc.DiscordIdentity{}) || claim.Browser != ([32]byte{}) || claim.Decision != ([32]byte{}) || claim.Submission != ([32]byte{}) {
			h.t.Fatalf("terminal %s retained credentials or claim", phase)
		}
	case "pending":
		if claim.Phase != svc.DiscordUnbound && claim.Phase != svc.DiscordBound {
			h.t.Fatalf("pending callback advanced to %d", claim.Phase)
		}
	case "staged", "available", "claimed", "identifying", "awaiting_approval", "approved", "issuing":
		want := map[string]svc.DiscordPhase{"staged": svc.DiscordStaged, "available": svc.DiscordAvailable, "claimed": svc.DiscordExchanging, "identifying": svc.DiscordExchanging, "awaiting_approval": svc.DiscordAwaitingApproval, "approved": svc.DiscordApproved, "issuing": svc.DiscordIssuing}[phase]
		if claim.Phase != want {
			h.t.Fatalf("%s phase %d, want %d", phase, claim.Phase, want)
		}
		if want >= svc.DiscordExchanging && claim.Code != "" {
			h.t.Fatal("claimed code retained in store")
		}
	}
}

func (h *browserTest) issued(w *httptest.ResponseRecorder, c *testClaim, account string, remember bool) {
	h.t.Helper()
	var body svc.AuthResult
	if json.Unmarshal(w.Body.Bytes(), &body) != nil || body.Account != account || len(body.AccessToken) != 43 || len(body.Device) != 32 || (body.RefreshToken != "") != remember || len(body.Entitlements) == 0 {
		h.t.Fatal("session shape differs from golden")
	}
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	last := h.repo.browserLog[len(h.repo.browserLog)-1]
	if last.Action != "discord.issue" || last.Outcome != "allow" || last.RequestID != w.Header().Get("X-Request-ID") || h.repo.v2[account].Device.ID != body.Device {
		h.t.Fatal("device/session was not coupled to issuance audit")
	}
	if h.repo.browser[c.ID].Phase != svc.DiscordTerminal {
		h.t.Fatal("201 did not spend the claim")
	}
}

// confirmRows returns the committed browser audit rows with one exact tuple.
func (h *browserTest) confirmRows(action, outcome, reason string) []svc.DiscordAudit {
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	var rows []svc.DiscordAudit
	for _, e := range h.repo.browserLog {
		if e.Action == action && e.Outcome == outcome && e.Reason == reason {
			rows = append(rows, e)
		}
	}
	return rows
}

// claimSubjectHex is the C pseudonym: the first 16 bytes of SHA-256 over the challenge ID.
func claimSubjectHex(id string) string {
	digest := sha256.Sum256([]byte(id))
	return fmt.Sprintf("%x", digest[:16])
}

// decisionActorHex is the D pseudonym: the first 16 bytes of HMAC-SHA-256 keyed by
// the flow epoch over "discord:" plus the verified Discord ID.
func (h *browserTest) decisionActorHex(c *testClaim, account string) string {
	h.repo.mu.Lock()
	epoch := h.repo.browser[c.ID].Epoch
	h.repo.mu.Unlock()
	mac := hmac.New(sha256.New, []byte(epoch))
	_, _ = mac.Write([]byte("discord:" + account))
	return fmt.Sprintf("%x", mac.Sum(nil)[:16])
}

// requireNotReady checks the generic interactive failure: no success content and no cookie clearing.
func (h *browserTest) requireNotReady(w *httptest.ResponseRecorder) {
	h.t.Helper()
	h.check(w, http.StatusServiceUnavailable)
	var body map[string]string
	if json.Unmarshal(w.Body.Bytes(), &body) != nil || len(body) != 2 || body["error"] != "not_ready" || body["requestId"] != w.Header().Get("X-Request-ID") {
		h.t.Fatalf("503 body differs from generic not_ready: %q", w.Body.String())
	}
	if w.Header().Get("Set-Cookie") != "" || w.Header().Get("Location") != "" || strings.Contains(w.Body.String(), "Waiting for Discord") {
		h.t.Fatal("failed confirmation returned success content, redirect or cookie clearing")
	}
}

func TestDiscordBrowserConfirmCommitsOneAuditRowPerTransition(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, http.StatusSeeOther)
	h.callback(c, "first", c.cookie)

	local := h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
	h.check(local, http.StatusOK)
	if !strings.Contains(local.Body.String(), "Waiting for Discord account verification") {
		t.Fatal("successful local confirmation did not render the waiting page")
	}
	rows := h.confirmRows("discord.confirm", "allow", "confirmed")
	if len(rows) != 1 || rows[0].RequestID != local.Header().Get("X-Request-ID") || rows[0].Actor != claimSubjectHex(c.ID) || rows[0].Subject != claimSubjectHex(c.ID) || !rows[0].At.Equal(qaUTC) {
		t.Fatalf("local confirmation audit rows = %+v, want one C->C row joined to request %q", rows, local.Header().Get("X-Request-ID"))
	}
	h.phase(c, "available")

	replay := h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
	h.check(replay, http.StatusUnauthorized)
	if n := len(h.confirmRows("discord.confirm", "allow", "confirmed")); n != 1 {
		t.Fatalf("replayed local confirmation committed %d success rows, want 1", n)
	}
	if denials := h.confirmRows("discord.confirm", "deny", "wrong_phase"); len(denials) != 1 || denials[0].RequestID != replay.Header().Get("X-Request-ID") {
		t.Fatalf("replayed local confirmation denials = %+v, want one existing wrong_phase denial", denials)
	}
	h.phase(c, "available")

	// The identity write in the poll is still unaudited (package 3), so this step
	// proves only the decision confirmation that follows it.
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), http.StatusAccepted)
	c.token = h.view(c.cookie, qaAccount)
	decisionID := h.decisionActorHex(c, qaAccount)
	approve := h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie)
	h.check(approve, http.StatusNoContent)
	if !strings.Contains(approve.Header().Get("Set-Cookie"), "Max-Age=0") {
		t.Fatal("approval did not clear the browser binding cookie")
	}
	approved := h.confirmRows("discord.confirm", "allow", "approved")
	if len(approved) != 1 || approved[0].RequestID != approve.Header().Get("X-Request-ID") || approved[0].Actor != decisionID || approved[0].Subject != claimSubjectHex(c.ID) || !approved[0].At.Equal(qaUTC) {
		t.Fatalf("approval audit rows = %+v, want one D->C row joined to request %q", approved, approve.Header().Get("X-Request-ID"))
	}
	h.phase(c, "approved")

	again := h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie)
	h.check(again, http.StatusUnauthorized)
	if n := len(h.confirmRows("discord.confirm", "allow", "approved")); n != 1 {
		t.Fatalf("replayed approval committed %d success rows, want 1", n)
	}
	h.phase(c, "approved")
}

func TestDiscordBrowserOverlappingConfirmCommitsOnce(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, http.StatusSeeOther)
	h.callback(c, "first", c.cookie)

	const attempts = 4
	results := make(chan *httptest.ResponseRecorder, attempts)
	start := make(chan struct{})
	var wg sync.WaitGroup
	for range attempts {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			results <- h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
		}()
	}
	close(start)
	wg.Wait()
	close(results)
	ok, denied := 0, 0
	for w := range results {
		switch w.Code {
		case http.StatusOK:
			ok++
		case http.StatusUnauthorized:
			denied++
		default:
			t.Fatalf("overlapping local confirmation returned status %d", w.Code)
		}
	}
	if ok != 1 || denied != attempts-1 {
		t.Fatalf("overlapping local confirmations: %d succeeded and %d were denied, want 1 and %d", ok, denied, attempts-1)
	}
	if n := len(h.confirmRows("discord.confirm", "allow", "confirmed")); n != 1 {
		t.Fatalf("overlapping local confirmations committed %d success rows, want 1", n)
	}
	if n := len(h.confirmRows("discord.confirm", "deny", "wrong_phase")); n != attempts-1 {
		t.Fatalf("overlapping local confirmations kept %d wrong_phase denials, want %d", n, attempts-1)
	}
	h.phase(c, "available")
}

func TestDiscordBrowserConfirmAuditFailureRollsBackPhase(t *testing.T) {
	t.Run("local code", func(t *testing.T) {
		h := newBrowserTest(t, false)
		c := h.create(qaStartCode, qaConfirmCode)
		h.bind(c, c.start, http.StatusSeeOther)
		h.callback(c, "first", c.cookie)
		h.repo.setAuditUnavailable(t, true)
		h.requireNotReady(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie))
		h.phase(c, "staged")
		if n := len(h.confirmRows("discord.confirm", "allow", "confirmed")); n != 0 {
			t.Fatalf("failed local confirmation committed %d success rows", n)
		}
		h.repo.setAuditUnavailable(t, false)
		retry := h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
		h.check(retry, http.StatusOK)
		if n := len(h.confirmRows("discord.confirm", "allow", "confirmed")); n != 1 {
			t.Fatalf("recovered local confirmation committed %d success rows, want 1", n)
		}
		h.phase(c, "available")
	})

	t.Run("decision", func(t *testing.T) {
		h := newBrowserTest(t, false)
		c := h.create(qaStartCode, qaConfirmCode)
		h.bind(c, c.start, http.StatusSeeOther)
		h.callback(c, "first", c.cookie)
		h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
		h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), http.StatusAccepted)
		c.token = h.view(c.cookie, qaAccount)
		h.repo.setAuditUnavailable(t, true)
		h.requireNotReady(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie))
		h.phase(c, "awaiting_approval")
		h.repo.mu.Lock()
		spent := h.repo.browser[c.ID].Decision == ([32]byte{})
		h.repo.mu.Unlock()
		if spent {
			t.Fatal("failed approval spent the decision token")
		}
		h.repo.setAuditUnavailable(t, false)
		h.check(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie), http.StatusNoContent)
		if n := len(h.confirmRows("discord.confirm", "allow", "approved")); n != 1 {
			t.Fatalf("recovered approval committed %d success rows, want 1", n)
		}
		h.phase(c, "approved")
	})
}

func TestDiscordBrowserConfirmRejectionCategoriesUnchanged(t *testing.T) {
	t.Run("wrong local code", func(t *testing.T) {
		h := newBrowserTest(t, false)
		c := h.create(qaStartCode, qaConfirmCode)
		h.bind(c, c.start, http.StatusSeeOther)
		h.callback(c, "first", c.cookie)
		w := h.request("POST", qaConfirm, "code=ZZZZZZZZZZZZ", c.cookie)
		h.check(w, http.StatusUnauthorized)
		denials := h.confirmRows("discord.confirm", "deny", "local_confirmation")
		if len(denials) != 1 || denials[0].RequestID != w.Header().Get("X-Request-ID") {
			t.Fatalf("wrong local code denials = %+v, want one local_confirmation denial", denials)
		}
		h.phase(c, "spent")
	})

	t.Run("rejected account", func(t *testing.T) {
		h := newBrowserTest(t, false)
		c := h.create(qaStartCode, qaConfirmCode)
		h.bind(c, c.start, http.StatusSeeOther)
		h.callback(c, "first", c.cookie)
		h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
		h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), http.StatusAccepted)
		c.token = h.view(c.cookie, qaAccount)
		w := h.request("POST", qaConfirm, "claimToken="+c.token+"&reject="+qaAccount, c.cookie)
		h.check(w, http.StatusNoContent)
		denials := h.confirmRows("discord.confirm", "deny", "account_rejected")
		if len(denials) != 1 || denials[0].RequestID != w.Header().Get("X-Request-ID") {
			t.Fatalf("rejected account denials = %+v, want one account_rejected denial", denials)
		}
		h.phase(c, "spent")
	})
}
