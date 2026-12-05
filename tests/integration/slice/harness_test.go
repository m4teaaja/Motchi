package slice_test

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/x509"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	svc "github.com/m4teaaja/Motchi/service"
)

const slicePayload = "synthetic standalone runtime payload for slice verification"

// memKey is the helper's device key boundary (in-memory test storage).
type memKey struct {
	priv ed25519.PrivateKey
	pub  ed25519.PublicKey
}

func (k *memKey) PublicKey() ed25519.PublicKey { return k.pub }
func (k *memKey) Sign(msg []byte) ([]byte, error) {
	return ed25519.Sign(k.priv, msg), nil
}

type memKeyStore struct {
	mu  sync.Mutex
	key provisioner.DeviceKey
}

func (s *memKeyStore) Load(context.Context) (provisioner.DeviceKey, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.key == nil {
		return nil, provisioner.ErrDeviceKeyNotFound
	}
	return s.key, nil
}

func (s *memKeyStore) Create(context.Context) (provisioner.DeviceKey, error) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return nil, err
	}
	k := &memKey{priv: priv, pub: pub}
	s.mu.Lock()
	s.key = k
	s.mu.Unlock()
	return k, nil
}

type memRemembered struct{}

func (memRemembered) Load(context.Context) ([]byte, error) {
	return nil, provisioner.ErrDeviceKeyNotFound
}
func (memRemembered) Store(context.Context, []byte) error          { return nil }
func (memRemembered) Rotate(context.Context, []byte, []byte) error { return nil }
func (memRemembered) Clear(context.Context) error                  { return nil }

// fakePresenter is the helper-local UI seam. It releases the two codes to the
// test "browser", then blocks OpenAuthorization until the browser has completed
// the start binding, provider-redirect callback and local-device confirmation.
type fakePresenter struct {
	mu             sync.Mutex
	start, confirm []byte
	startURL       string
	codesCh        chan struct{}
	openedCh       chan struct{}
	confirmDone    chan struct{}
}

func newFakePresenter() *fakePresenter {
	return &fakePresenter{codesCh: make(chan struct{}), openedCh: make(chan struct{}), confirmDone: make(chan struct{})}
}

func (p *fakePresenter) PresentCodes(_ context.Context, start, confirm []byte) error {
	p.mu.Lock()
	p.start, p.confirm = append([]byte(nil), start...), append([]byte(nil), confirm...)
	p.mu.Unlock()
	close(p.codesCh)
	return nil
}

func (p *fakePresenter) OpenAuthorization(_ context.Context, url string) error {
	p.mu.Lock()
	p.startURL = url
	p.mu.Unlock()
	close(p.openedCh)
	select {
	case <-p.confirmDone:
		return nil
	case <-time.After(25 * time.Second):
		return errors.New("browser confirmation did not complete before cutoff")
	}
}

func (p *fakePresenter) ClearCodes() {
	p.mu.Lock()
	p.start, p.confirm = nil, nil
	p.mu.Unlock()
}

// pipeClock is the qualified pair timebase seam for owned QA.
type pipeClock struct{ start time.Time }

func newPipeClock() *pipeClock { return &pipeClock{start: time.Now()} }

func (c *pipeClock) Tick() uint64 { return uint64(time.Since(c.start) / time.Millisecond) }

func (c *pipeClock) Sample() (time.Time, uint64, uint64, error) {
	mono := uint64(time.Since(c.start) / time.Millisecond)
	return time.Now(), mono, mono + 120000, nil
}

type fakeCustody struct{ calls int }

func (c *fakeCustody) Confirm(context.Context, *provisioner.StagedArtifact, provisioner.Ready) error {
	c.calls++
	return nil
}

type fakeReadiness struct{}

func (fakeReadiness) CorrelatedReady(context.Context, uint32, [16]byte) bool { return true }

// helperSide is one fresh S06 helper composition bound to the shared service.
type helperSide struct {
	coordinator *provisioner.Coordinator
	httpAuth    *provisioner.HTTPV2Authenticator
	presenter   *fakePresenter
	custody     *fakeCustody
	pipeClock   *pipeClock
	authFunc    provisioner.V2Authenticator
}

// harness composes the real S07 service handler (with its signed immutable
// inventory) and the real S06 helper.
type harness struct {
	t               *testing.T
	discord         *fakeDiscord
	inventory       *svc.SignedInventory
	fixture         *signedFixture
	server          *httptest.Server
	origin          string
	caPool          *x509.CertPool
	events          chan svc.RequestEvent
	browserRuns     int
	requestClosed   chan error
	cancelTarget    *atomic.Bool
	releaseRequests atomic.Int64
	tokenOutages    atomic.Int64
	tokenCaptures   atomic.Int64
	secretMu        sync.Mutex
	capturedSecrets []string

	store       policy.Store
	stagingRoot string
	keyStore    *memKeyStore
	tokenSrv    *httptest.Server

	helper *helperSide
}

func newHarness(t *testing.T, wrappers ...func(http.Handler) http.Handler) *harness {
	t.Helper()
	repo := newQARepo()
	return newHarnessWithFixture(t, newSignedFixture(t, slicePayload), repo, repo.audit, wrappers...)
}

type discordFault uint8

const (
	discordFaultNone discordFault = iota
	discordFaultOAuth
	discordFaultMembership
)

// newHarnessWithDiscordFault is the sole outage injection seam; default
// scenarios continue through the identical successful fake provider path.
func newHarnessWithDiscordFault(t *testing.T, fault discordFault) *harness {
	repo := newQARepo()
	return newHarnessWithFixtureAndDiscordFault(t, newSignedFixture(t, slicePayload), repo, repo.audit, fault)
}

// newHarnessWithRepository keeps the slice composition identical while letting
// integration tests select an explicitly prepared repository and audit writer.
func newHarnessWithRepository(t *testing.T, repo svc.V2Repository, audit svc.AuditWriter, wrappers ...func(http.Handler) http.Handler) *harness {
	t.Helper()
	return newHarnessWithFixture(t, newSignedFixture(t, slicePayload), repo, audit, wrappers...)
}

func newHarnessWithFixture(t *testing.T, fixture *signedFixture, repo svc.V2Repository, audit svc.AuditWriter, wrappers ...func(http.Handler) http.Handler) *harness {
	return newHarnessWithFixtureAndDiscordFault(t, fixture, repo, audit, discordFaultNone, wrappers...)
}

func newHarnessWithFixtureAndDiscordFault(t *testing.T, fixture *signedFixture, repo svc.V2Repository, audit svc.AuditWriter, fault discordFault, wrappers ...func(http.Handler) http.Handler) *harness {
	t.Helper()
	h := &harness{t: t, events: make(chan svc.RequestEvent, 256), keyStore: &memKeyStore{}}
	if repo == nil || audit == nil {
		t.Fatal("slice repository and audit writer are required")
	}
	h.fixture = fixture

	// Fake Discord token endpoint over loopback TLS (enrolled origin/path only).
	h.tokenSrv = httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/api/v10/oauth2/token" {
			w.WriteHeader(418)
			return
		}
		if r.Method != http.MethodPost || r.Header.Get("Content-Type") != "application/x-www-form-urlencoded" ||
			r.Header.Get("Authorization") != "" || r.ParseForm() != nil ||
			r.PostForm.Get("grant_type") != "authorization_code" ||
			r.PostForm.Get("client_id") != qaAccount ||
			r.PostForm.Get("client_secret") != qaSecret ||
			r.PostForm.Get("code_verifier") == "" || r.PostForm.Get("code") == "" {
			w.WriteHeader(400)
			return
		}
		if fault == discordFaultOAuth {
			h.tokenOutages.Add(1)
			w.WriteHeader(http.StatusServiceUnavailable)
			return
		}
		_, _ = io.WriteString(w, `{"access_token":"`+qaOAuthTok+`","token_type":"Bearer","scope":"identify"}`)
	}))
	t.Cleanup(h.tokenSrv.Close)

	// Real S07 service handler over loopback TLS with a disposable CA.
	ts := httptest.NewUnstartedServer(nil)
	h.origin = "https://" + ts.Listener.Addr().String()
	cfg := svc.Config{
		DiscordClientID: qaAccount, DiscordClientSecret: qaSecret, DiscordBotToken: qaBot,
		DiscordGuildID: qaGuildID, DiscordRoleCustomer: roleCust, DiscordRoleBetaTester: roleBeta,
		DiscordRoleDeveloper: roleDev, DiscordRoleAdmin: roleAdmin,
		DiscordRedirectURI: h.origin + "/v2/sessions/discord/callback",
		Environment:        "development", V2QARepository: true, PublicURL: h.origin, ProofIssuer: qaIssuer, ProofAudience: qaAudience,
	}
	h.discord = newFakeDiscord()
	if fault == discordFaultMembership {
		h.discord.membershipErr = svc.ErrUnavailable
	}
	transport := h.tokenTransport()
	anchor := time.Now()
	flow, err := svc.NewDiscordV2QA(cfg, repo, h.discord, transport, func() (time.Time, time.Duration) {
		return time.Now(), time.Since(anchor)
	})
	if err != nil {
		t.Fatalf("NewDiscordV2: %v", err)
	}
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 0}
	h.inventory, err = svc.NewSignedInventory(host, h.fixture.rootID, time.Now, audit)
	if err != nil {
		t.Fatalf("NewSignedInventory: %v", err)
	}
	in := h.fixture.input(1)
	if _, verr := tuf.Verify(h.fixture.rootID, in.TUF, host, in.Name, time.Now()); verr != nil {
		t.Fatalf("tuf.Verify: %v", verr)
	}
	if err := h.inventory.Activate(context.Background(), []svc.ReleaseInput{in}); err != nil {
		t.Fatalf("Activate: %v", err)
	}
	server := &svc.Server{
		DiscordV2: flow,
		Inventory: h.inventory,
		Config: svc.ServerConfig{
			V2QA: true, ListenerMode: svc.PublicListenerV2,
			Telemetry:      h.events,
			V2BindingKey:   []byte(strings.Repeat("s", 32)),
			SpoolDirectory: t.TempDir(),
		},
	}
	_ = os.MkdirAll(server.Config.SpoolDirectory, 0700)
	baseHandler := server.QAHandler()
	var handler http.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasPrefix(r.URL.Path, "/v1/releases/") {
			h.releaseRequests.Add(1)
		}
		capture := strings.HasPrefix(r.URL.Path, "/v2/")
		cw := &captureResponseWriter{ResponseWriter: w, capture: capture}
		baseHandler.ServeHTTP(cw, r)
		if capture {
			h.captureResponseSecrets(cw.body.Bytes())
		}
	})
	if len(wrappers) > 1 {
		t.Fatal("at most one handler wrapper is supported")
	}
	if len(wrappers) == 1 {
		handler = wrappers[0](handler)
	}
	ts.Config.Handler = handler
	ts.StartTLS()
	t.Cleanup(ts.Close)
	t.Cleanup(func() {
		closeCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		_ = flow.Close(closeCtx)
	})
	h.server = ts
	h.caPool = ts.Client().Transport.(*http.Transport).TLSClientConfig.RootCAs

	// Staging root and enrolled S05 store (shell-supplied trust inputs).
	stagingTemp := t.TempDir()
	h.stagingRoot, err = filepath.EvalSymlinks(stagingTemp)
	if err != nil {
		t.Fatalf("resolve isolated staging root %q: %v", stagingTemp, err)
	}
	if err := os.MkdirAll(h.stagingRoot, 0700); err != nil {
		t.Fatalf("staging root: %v", err)
	}
	t.Cleanup(func() { _ = os.RemoveAll(h.stagingRoot) })
	h.store = policy.Store{
		Path:  filepath.Join(h.stagingRoot, "trust", "state.json"),
		Clock: policy.SystemClock{},
		ClockPolicy: policy.ClockPolicy{
			Earliest: time.Now().Add(-time.Hour), Latest: time.Now().Add(72 * time.Hour), MaxRegression: 5 * time.Minute,
		},
		Timeout: 20 * time.Second,
	}
	if err := h.store.Enroll(context.Background(), policy.Test, h.fixture.rootID); err != nil {
		t.Fatalf("enroll store: %v", err)
	}

	h.helper = h.newHelper(host)
	return h
}

type captureResponseWriter struct {
	http.ResponseWriter
	capture bool
	body    bytes.Buffer
}

func (w *captureResponseWriter) Write(p []byte) (int, error) {
	if w.capture {
		_, _ = w.body.Write(p)
	}
	return w.ResponseWriter.Write(p)
}

func (h *harness) captureResponseSecrets(body []byte) {
	var value any
	var found []string
	var visit func(any, bool)
	visit = func(node any, tokenField bool) {
		switch item := node.(type) {
		case map[string]any:
			for key, child := range item {
				normalized := strings.ToLower(key)
				if text, ok := child.(string); ok && text != "" && normalized == "accesstoken" {
					// Counts only issued session tokens, so the audit scan cannot
					// pass on challenge or claim values alone.
					h.tokenCaptures.Add(1)
				}
				visit(child, strings.Contains(normalized, "token") && !strings.Contains(normalized, "type"))
			}
		case []any:
			for _, child := range item {
				visit(child, tokenField)
			}
		case string:
			if tokenField && item != "" {
				found = append(found, item)
			}
		}
	}
	if json.Unmarshal(body, &value) == nil {
		visit(value, false)
	}
	if len(found) == 0 {
		lower := strings.ToLower(string(body))
		for _, key := range []string{"sessiontoken", "refreshtoken", "continuationtoken", "claimtoken"} {
			needle := `name="` + key + `" value="`
			if i := strings.Index(lower, needle); i >= 0 {
				start := i + len(needle)
				if end := strings.IndexByte(string(body[start:]), '"'); end > 0 {
					found = append(found, string(body[start:start+end]))
				}
			}
		}
	}
	h.secretMu.Lock()
	h.capturedSecrets = append(h.capturedSecrets, found...)
	h.secretMu.Unlock()
}

func (h *harness) captureSecret(value string) {
	if value == "" {
		return
	}
	h.secretMu.Lock()
	h.capturedSecrets = append(h.capturedSecrets, value)
	h.secretMu.Unlock()
}

func (h *harness) secretsForAudit() []string {
	h.secretMu.Lock()
	defer h.secretMu.Unlock()
	secrets := append([]string(nil), h.capturedSecrets...)
	h.helper.presenter.mu.Lock()
	defer h.helper.presenter.mu.Unlock()
	if len(h.helper.presenter.start) != 0 {
		secrets = append(secrets, string(h.helper.presenter.start))
	}
	if len(h.helper.presenter.confirm) != 0 {
		secrets = append(secrets, string(h.helper.presenter.confirm))
	}
	return secrets
}

// newHelper builds a fresh S06 helper composition sharing the service trust.
// Launch stays disabled; custody and readiness are the fake launcher seams.
func (h *harness) newHelper(host policy.Host) *helperSide {
	return h.newHelperWithTrust(host, h.stagingRoot, h.store, h.keyStore)
}

func (h *harness) newIsolatedHelper(host policy.Host) (*helperSide, string) {
	root, err := os.MkdirTemp("", "motchi-slice-isolated-")
	if err != nil {
		h.t.Fatal(err)
	}
	resolved, err := filepath.EvalSymlinks(root)
	if err != nil {
		h.t.Fatal(err)
	}
	store := policy.Store{Path: filepath.Join(resolved, "trust", "state.json"), Clock: policy.SystemClock{}, ClockPolicy: policy.ClockPolicy{Earliest: time.Now().Add(-time.Hour), Latest: time.Now().Add(72 * time.Hour), MaxRegression: 5 * time.Minute}, Timeout: 20 * time.Second}
	if err := store.Enroll(context.Background(), policy.Test, h.fixture.rootID); err != nil {
		h.t.Fatal(err)
	}
	h.t.Cleanup(func() { _ = os.RemoveAll(resolved) })
	return h.newHelperWithTrust(host, resolved, store, &memKeyStore{}), resolved
}

func (h *harness) newHelperWithTrust(host policy.Host, stagingRoot string, store policy.Store, keyStore *memKeyStore) *helperSide {
	httpClient, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: h.origin, RootCAs: h.caPool})
	if err != nil {
		h.t.Fatalf("NewHTTPClient: %v", err)
	}
	presenter := newFakePresenter()
	httpAuth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{
		HTTP: httpClient, Issuer: qaIssuer, Audience: qaAudience,
		DiscordClientID: qaAccount, RedirectURI: h.origin + "/v2/sessions/discord/callback",
		KeyStore: keyStore, Remembered: memRemembered{}, Presenter: presenter,
		HWID: func(context.Context) ([]byte, error) { return []byte("qa-disposable-hwid"), nil },
	})
	if err != nil {
		h.t.Fatalf("NewHTTPV2Authenticator: %v", err)
	}
	coordinator, err := provisioner.New(httpClient, httpAuth, provisioner.ShellTrust{
		StagingRoot: stagingRoot, Root: h.fixture.rootID, RootBytes: h.fixture.root, Host: host, Store: store,
	})
	if err != nil {
		h.t.Fatalf("New coordinator: %v", err)
	}
	custody := &fakeCustody{}
	pc := newPipeClock()
	authFunc := func(ctx context.Context, mode byte, remember bool) (provisioner.Session, []provisioner.Channel, error) {
		rb := byte(0)
		if remember {
			rb = 1
		}
		return httpAuth.Authenticate(ctx, provisioner.DeviceCredential{mode, rb})
	}
	return &helperSide{coordinator: coordinator, httpAuth: httpAuth, presenter: presenter, custody: custody, pipeClock: pc, authFunc: authFunc}
}

func repoRoot(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		if _, err := os.Stat(filepath.Join(dir, "AGENTS.md")); err == nil {
			return dir
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Fatal("repository root not found")
		}
		dir = parent
	}
}

func (h *harness) tokenTransport() http.RoundTripper {
	trust := h.tokenSrv.Client().Transport.(*http.Transport).Clone()
	trust.DisableKeepAlives = true
	local, _ := url.Parse(h.tokenSrv.URL)
	return tokenRoundTripper{local: local, trust: trust}
}

type tokenRoundTripper struct {
	local *url.URL
	trust *http.Transport
}

func (t tokenRoundTripper) RoundTrip(r *http.Request) (*http.Response, error) {
	if r.URL.Scheme != "https" || r.URL.Host != "discord.com" || r.URL.Path != "/api/v10/oauth2/token" {
		return nil, svc.ErrUnavailable
	}
	clone := r.Clone(r.Context())
	clone.URL.Host = t.local.Host
	return t.trust.RoundTrip(clone)
}

// browser is the test "browser" http client with a cookie jar. It performs the
// Discord start/callback/confirm leg exactly as the contract requires and never
// follows a redirect (the 303s are observed for state extraction and stripping).
type browser struct {
	t      *testing.T
	origin string
	client *http.Client
	cookie string
}

func newBrowser(t *testing.T, h *harness) *browser {
	// Each simulated manual browser session gets its own loopback source so the
	// fixed per-source admission budget does not make the second fresh-start
	// scenario depend on waiting for the one-minute production window.
	localIP := net.IPv4(127, 0, 0, byte(1+h.browserRuns))
	h.browserRuns++
	transport := h.server.Client().Transport.(*http.Transport).Clone()
	transport.DialContext = (&net.Dialer{LocalAddr: &net.TCPAddr{IP: localIP}}).DialContext
	client := &http.Client{
		Transport:     transport,
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}
	return &browser{t: t, origin: h.origin, client: client}
}

func (b *browser) request(method, path, body string, origin bool) (int, string, http.Header) {
	var reader io.Reader
	if body != "" {
		reader = strings.NewReader(body)
	}
	req, err := http.NewRequest(method, b.origin+path, reader)
	if err != nil {
		b.t.Fatalf("browser request: %v", err)
	}
	if method == http.MethodPost {
		req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
		if origin {
			req.Header.Set("Origin", b.origin)
		}
	}
	if b.cookie != "" {
		req.Header.Set("Cookie", b.cookie)
	}
	resp, err := b.client.Do(req)
	if err != nil {
		b.t.Fatalf("browser %s %s: %v", method, path, err)
	}
	defer resp.Body.Close()
	data, _ := io.ReadAll(resp.Body)
	if sc := resp.Header.Get("Set-Cookie"); sc != "" {
		if strings.HasPrefix(sc, "__Host-motchi-discord=") {
			b.cookie, _, _ = strings.Cut(sc, ";")
		} else if sc == "__Host-motchi-discord=; Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age=0" {
			b.cookie = ""
		}
	}
	return resp.StatusCode, string(data), resp.Header
}

// runBrowserLeg performs the start page, start binding, provider-redirect
// callback and local-device confirmation, then the claim-bound account approval.
func (h *harness) runBrowserLeg() {
	t := h.t
	b := newBrowser(t, h)

	waitSliceSignal(t, h.helper.presenter.codesCh, "presenter codes")
	waitSliceSignal(t, h.helper.presenter.openedCh, "browser authorization open")
	startCode := string(h.helper.presenter.start)
	confirmCode := string(h.helper.presenter.confirm)
	h.captureSecret(startCode)
	h.captureSecret(confirmCode)

	if status, _, _ := b.request(http.MethodGet, "/v2/sessions/discord/start", "", false); status != 200 {
		t.Fatalf("start page status %d", status)
	}
	_, _, header := b.request(http.MethodPost, "/v2/sessions/discord/start", "code="+startCode, true)
	loc := header.Get("Location")
	if loc == "" {
		t.Fatalf("start redirect missing")
	}
	lu, err := url.Parse(loc)
	if err != nil {
		t.Fatalf("start redirect: %v", err)
	}
	state := lu.Query().Get("state")

	cb := "/v2/sessions/discord/callback?state=" + url.QueryEscape(state) +
		"&iss=" + url.QueryEscape("https://discord.com") + "&code=" + url.QueryEscape("fixture-oauth-code")
	if status, _, _ := b.request(http.MethodGet, cb, "", false); status != 303 {
		t.Fatalf("callback status %d", status)
	}
	if status, _, _ := b.request(http.MethodPost, "/v2/sessions/discord/confirm", "code="+confirmCode, true); status != 200 {
		t.Fatalf("confirm status %d", status)
	}
	close(h.helper.presenter.confirmDone)

	deadline := time.Now().Add(15 * time.Second)
	var token string
	pollStatuses := make(map[int]int)
	waitingPages := 0
	for time.Now().Before(deadline) {
		status, body, _ := b.request(http.MethodGet, "/v2/sessions/discord/callback", "", false)
		pollStatuses[status]++
		if strings.Contains(body, "Waiting for Discord account verification") {
			waitingPages++
		}
		if i := strings.Index(body, `name="claimToken" value="`); i >= 0 {
			rest := body[i+len(`name="claimToken" value="`):]
			if j := strings.Index(rest, `"`); j >= 0 {
				token = rest[:j]
				break
			}
		}
		time.Sleep(time.Second)
	}
	if token == "" {
		t.Fatalf("verified-account page never rendered: poll statuses=%v waiting pages=%d", pollStatuses, waitingPages)
	}
	if status, _, _ := b.request(http.MethodPost, "/v2/sessions/discord/confirm", "claimToken="+token+"&approve="+qaAccount, true); status != 204 {
		t.Fatalf("account approval status %d", status)
	}
}

func waitSliceSignal(t *testing.T, signal <-chan struct{}, label string) {
	t.Helper()
	select {
	case <-signal:
	case <-time.After(20 * time.Second):
		t.Fatalf("timed out waiting for %s", label)
	}
}
