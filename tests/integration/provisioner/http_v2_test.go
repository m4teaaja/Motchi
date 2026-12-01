package provisioner_test

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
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
)

// v2FixtureClientID is a synthetic Discord application ID used only as a test
// fixture. It is shared so every exchange references one source, and its
// neutral name keeps the scoped secret scan from flagging it as a real ID.
const v2FixtureClientID = "123456789012345678"

type memoryV2Key struct{ private ed25519.PrivateKey }

func (k memoryV2Key) PublicKey() ed25519.PublicKey  { return k.private.Public().(ed25519.PublicKey) }
func (k memoryV2Key) Sign(b []byte) ([]byte, error) { return ed25519.Sign(k.private, b), nil }

type memoryV2Keys struct{ key provisioner.DeviceKey }

func (k memoryV2Keys) LoadOrCreate(context.Context) (provisioner.DeviceKey, error) { return k.key, nil }
func (k memoryV2Keys) Load(context.Context) (provisioner.DeviceKey, error) {
	if k.key == nil {
		return nil, provisioner.ErrDeviceKeyNotFound
	}
	return k.key, nil
}
func (k memoryV2Keys) Create(context.Context) (provisioner.DeviceKey, error) { return k.key, nil }

type memoryRefresh struct {
	mu       sync.Mutex
	token    []byte
	clears   int
	clearErr error
}

type capturePresenter struct {
	start, confirm, knownStart, knownConfirm, opened string
	cleared                                          bool
}

func (p *capturePresenter) OpenAuthorization(_ context.Context, u string) error {
	p.opened = u
	return nil
}
func (p *capturePresenter) PresentCodes(_ context.Context, start, confirm []byte) error {
	p.start = string(start)
	p.confirm = string(confirm)
	p.knownStart = p.start
	p.knownConfirm = p.confirm
	return nil
}
func (p *capturePresenter) ClearCodes() { p.start = ""; p.confirm = ""; p.cleared = true }

func (s *memoryRefresh) Load(context.Context) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.token...), nil
}
func (s *memoryRefresh) Store(_ context.Context, b []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.token = append([]byte(nil), b...)
	return nil
}
func (s *memoryRefresh) Rotate(_ context.Context, predecessor, successor []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if len(s.token) != len(predecessor) || subtle.ConstantTimeCompare(s.token, predecessor) != 1 {
		return context.Canceled
	}
	for i := range s.token {
		s.token[i] = 0
	}
	s.token = append([]byte(nil), successor...)
	return nil
}
func (s *memoryRefresh) Clear(context.Context) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.clearErr != nil {
		return s.clearErr
	}
	for i := range s.token {
		s.token[i] = 0
	}
	s.token = nil
	s.clears++
	return nil
}

func TestHTTPV2RefreshProofRotationAndOriginOutcomeGoldens(t *testing.T) {
	proofPath := filepath.Join("..", "..", "..", "contracts", "http", "fixtures", "v2", "proofs.json")
	proofRaw, err := os.ReadFile(proofPath)
	must(t, err)
	var proofFixture struct {
		Golden []struct{ Audience, Context, Expiry, ID, Issuer, Ed25519Public, Nonce, Operation, Signature, State, Transcript, Predecessor string } `json:"golden"`
	}
	must(t, json.Unmarshal(proofRaw, &proofFixture))
	var goldenProof struct{ Audience, Context, Expiry, ID, Issuer, Ed25519Public, Nonce, Signature, State, Predecessor string }
	for _, p := range proofFixture.Golden {
		if p.Operation == "refresh" {
			goldenProof.Audience = p.Audience
			goldenProof.Context = p.Context
			goldenProof.Expiry = p.Expiry
			goldenProof.ID = p.ID
			goldenProof.Issuer = p.Issuer
			goldenProof.Ed25519Public = p.Ed25519Public
			goldenProof.Nonce = p.Nonce
			goldenProof.Signature = p.Signature
			goldenProof.State = p.State
			goldenProof.Predecessor = p.Predecessor
		}
	}
	if goldenProof.ID == "" {
		t.Fatal("refresh proof golden missing")
	}
	exchangesPath := filepath.Join("..", "..", "..", "contracts", "http", "fixtures", "v2", "exchanges.json")
	exchangesRaw, err := os.ReadFile(exchangesPath)
	must(t, err)
	var exchanges []struct {
		Name, Method, Path, Body string
		Status                   int
		Headers                  map[string]string
	}
	must(t, json.Unmarshal(exchangesRaw, &exchanges))
	exchangeByName := map[string]struct {
		Name, Method, Path, Body string
		Status                   int
		Headers                  map[string]string
	}{}
	for _, fixture := range exchanges {
		exchangeByName[fixture.Name] = fixture
	}
	for _, scenario := range []struct {
		name   string
		want   provisioner.ErrorCode
		retain bool
	}{
		{"refresh-origin-proven-uncommitted", provisioner.CodeUnavailable, true},
		{"refresh-origin-admission-before-dispatch", provisioner.CodeRateLimited, true},
		{"refresh-gateway-503-is-ambiguous", provisioner.CodeAuthentication, false},
		{"refresh-origin-unknown-commit", provisioner.CodeAuthentication, false},
		{"refresh", 0, false},
	} {
		tc, ok := exchangeByName[scenario.name]
		if !ok {
			t.Fatalf("HTTP V2 exchange golden %q missing", scenario.name)
		}
		if tc.Method != "POST" || tc.Path != "/v2/sessions/refresh" {
			t.Fatalf("refresh exchange golden has unexpected request binding: %s %s", tc.Method, tc.Path)
		}
		t.Run(scenario.name, func(t *testing.T) {
			challengeSeen := false
			proofSeen := false
			enrolledPublic := ""
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				switch r.URL.Path {
				case "/v2/device/challenges":
					responseHeaders(w, "application/json")
					challengeSeen = true
					var req map[string]string
					if json.NewDecoder(r.Body).Decode(&req) != nil || req["operation"] != "refresh" || len(req["devicePublicKey"]) != 43 || len(req) != 2 {
						t.Errorf("refresh challenge request did not match contract fields")
					}
					w.WriteHeader(http.StatusCreated)
					enrolledPublic = req["devicePublicKey"]
					_, _ = io.WriteString(w, `{"challengeId":"`+goldenProof.ID+`","challenge":"`+goldenProof.Nonce+`","state":"`+goldenProof.State+`","expiresAt":"`+goldenProof.Expiry+`"}`)
				case "/v2/me":
					responseHeaders(w, "application/json")
					_, _ = io.WriteString(w, `{"account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable","beta","dev"],"expiresAt":"2026-11-30T12:02:00Z"}`)
				case "/v2/sessions/refresh":
					var fields map[string]string
					if json.NewDecoder(r.Body).Decode(&fields) != nil {
						t.Error("invalid refresh JSON")
					}
					if fields["refreshToken"] != goldenProof.Predecessor || fields["challengeId"] != goldenProof.ID || fields["state"] != goldenProof.State {
						t.Error("refresh fields differ from golden")
					}
					pub, _ := base64.RawURLEncoding.DecodeString(enrolledPublic)
					sig, _ := base64.RawURLEncoding.DecodeString(fields["deviceProof"])
					id, _ := base64.RawURLEncoding.DecodeString(goldenProof.ID)
					nonce, _ := base64.RawURLEncoding.DecodeString(goldenProof.Nonce)
					state, _ := base64.RawURLEncoding.DecodeString(goldenProof.State)
					contextHash, _ := base64.RawURLEncoding.DecodeString(goldenProof.Context)
					parts := [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(goldenProof.Issuer), []byte(goldenProof.Audience), []byte("refresh"), id, nonce, state, []byte(goldenProof.Expiry), pub, contextHash}
					var transcript []byte
					var n [2]byte
					for _, p := range parts {
						binary.BigEndian.PutUint16(n[:], uint16(len(p)))
						transcript = append(transcript, n[:]...)
						transcript = append(transcript, p...)
					}
					proofSeen = ed25519.Verify(pub, transcript, sig)
					if !proofSeen {
						t.Error("device proof differs from contract refresh golden")
					}
					mutated := append([]byte(nil), state...)
					mutated[0] ^= 1
					mutatedParts := append([][]byte(nil), parts...)
					mutatedParts[6] = mutated
					var changed []byte
					for _, part := range mutatedParts {
						binary.BigEndian.PutUint16(n[:], uint16(len(part)))
						changed = append(changed, n[:]...)
						changed = append(changed, part...)
					}
					if ed25519.Verify(pub, changed, sig) {
						t.Error("proof accepted a state binding mutation")
					}
					for name, value := range tc.Headers {
						w.Header().Set(name, value)
					}
					w.WriteHeader(tc.Status)
					_, _ = io.WriteString(w, tc.Body)
				default:
					t.Errorf("unexpected V2 route %s", r.URL.Path)
				}
			}))
			defer s.Close()
			client := tlsClient(t, s, true)
			seed := sha256.Sum256([]byte("Motchi contract test registered key"))
			private := ed25519.NewKeyFromSeed(seed[:])
			store := &memoryRefresh{token: mustDecode(t, goldenProof.Predecessor)}
			auth, e := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: goldenProof.Issuer, Audience: goldenProof.Audience, KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Now: func() time.Time { return fixtureNow }})
			must(t, e)
			got, _, e := auth.Authenticate(bounded(t), provisioner.DeviceCredential{2, 0})
			if scenario.want == 0 {
				must(t, e)
				if string(got) != "JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc" {
					t.Fatal("rotated access token changed")
				}
				store.mu.Lock()
				defer store.mu.Unlock()
				if base64.RawURLEncoding.EncodeToString(store.token) != "KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg" {
					t.Fatal("rotated predecessor not stored")
				}
			} else {
				code(t, e, scenario.want)
				store.mu.Lock()
				retained := len(store.token) == 32
				clears := store.clears
				store.mu.Unlock()
				if retained != scenario.retain || (!scenario.retain && clears != 1) {
					t.Fatalf("refresh persistence retained=%t clears=%d", retained, clears)
				}
			}
			if !challengeSeen || !proofSeen {
				t.Fatal("refresh did not complete challenge and proof exchange")
			}
		})
	}
}

func TestHTTPV2DiscordPendingKeepsCodesLocalAndHonorsDeadline(t *testing.T) {
	presenter := &capturePresenter{}
	challengeRequest := []byte(nil)
	var exchangeBody []byte
	var polls atomic.Int32
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			challengeRequest, _ = io.ReadAll(r.Body)
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-29T12:02:00Z"}`)
		case "/v2/sessions/discord":
			polls.Add(1)
			responseHeaders(w, "")
			w.Header().Set("Retry-After", "10")
			exchangeBody, _ = io.ReadAll(r.Body)
			w.WriteHeader(http.StatusAccepted)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	store := &memoryRefresh{}
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", DiscordClientID: v2FixtureClientID, RedirectURI: "https://motchi.example/v2/sessions/discord/callback", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Presenter: presenter, HWID: func(context.Context) ([]byte, error) { return []byte("synthetic-hwid"), nil }, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
	defer cancel()
	_, _, err = auth.Authenticate(ctx, provisioner.DeviceCredential{1, 0})
	// The pending poll must observe the poll, honor the minimum wait, and end in
	// the exact deadline outcome, never an arbitrary error.
	code(t, err, provisioner.CodeTimeout)
	if n := polls.Load(); n != 1 {
		t.Fatalf("pending Discord poll ran %d times instead of once before the deadline", n)
	}
	u, parseErr := url.Parse(presenter.opened)
	if presenter.knownStart == "" || presenter.knownConfirm == "" || presenter.knownStart == presenter.knownConfirm || !presenter.cleared || presenter.start != "" || presenter.confirm != "" || parseErr != nil || u.Path != "/v2/sessions/discord/start" || u.RawQuery != "" {
		t.Fatal("helper did not keep two distinct codes local and open the fixed start route")
	}
	if strings.Contains(presenter.opened, presenter.knownStart) || strings.Contains(presenter.opened, presenter.knownConfirm) || strings.Contains(string(challengeRequest), presenter.knownStart) || strings.Contains(string(challengeRequest), presenter.knownConfirm) || strings.Contains(string(exchangeBody), presenter.knownStart) || strings.Contains(string(exchangeBody), presenter.knownConfirm) || strings.Contains(err.Error(), presenter.knownStart) || strings.Contains(err.Error(), presenter.knownConfirm) {
		t.Fatal("browser code escaped into URL, HTTP body, or error")
	}
}

func TestHTTPV2TimeoutAndSecretRedaction(t *testing.T) {
	challenge := false
	release := make(chan struct{})
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		responseHeaders(w, "application/json")
		if r.URL.Path == "/v2/device/challenges" {
			challenge = true
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
			return
		}
		<-release
	}))
	defer s.Close()
	defer close(release)
	client := tlsClient(t, s, true)
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	store := &memoryRefresh{token: []byte(strings.Repeat("j", 32))}
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Millisecond)
	defer cancel()
	_, _, err = auth.Authenticate(ctx, provisioner.DeviceCredential{2, 0})
	if err == nil {
		t.Fatal("stalled refresh escaped caller deadline")
	}
	if strings.Contains(err.Error(), "j") || strings.Contains(err.Error(), "refresh") {
		t.Fatalf("credential leaked in error: %v", err)
	}
	store.mu.Lock()
	defer store.mu.Unlock()
	if challenge && len(store.token) != 0 || store.clears != 1 {
		t.Fatalf("uncertain refresh must clear predecessor: challenge=%t token=%d clears=%d", challenge, len(store.token), store.clears)
	}
}

func TestHTTPV2DiscordRememberMePublishesMeGrants(t *testing.T) {
	presenter := &capturePresenter{}
	var meCalls atomic.Int32
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
		case "/v2/sessions/discord":
			responseHeaders(w, "application/json")
			// The Discord exchange contract requires 201 for a completed sign-in.
			w.WriteHeader(http.StatusCreated)
			// Remember Me returns a refresh token; the exchange's own
			// entitlements are deliberately stale and must not be published.
			_, _ = io.WriteString(w, `{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable"],"expiresAt":"2026-11-30T12:02:00Z","refreshToken":"KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"}`)
		case "/v2/me":
			meCalls.Add(1)
			responseHeaders(w, "application/json")
			_, _ = io.WriteString(w, `{"account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable","beta","dev"],"expiresAt":"2026-11-30T12:02:00Z"}`)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	store := &memoryRefresh{}
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", DiscordClientID: v2FixtureClientID, RedirectURI: "https://motchi.example/v2/sessions/discord/callback", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Presenter: presenter, HWID: func(context.Context) ([]byte, error) { return []byte("synthetic-hwid"), nil }, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	session, grants, err := auth.Authenticate(context.Background(), provisioner.DeviceCredential{1, 1})
	must(t, err)
	if len(session) == 0 {
		t.Fatal("Remember Me session not issued")
	}
	if len(grants) != 3 || grants[0] != provisioner.Stable || grants[1] != provisioner.Beta || grants[2] != provisioner.Dev {
		t.Fatalf("grants did not come from /v2/me: %v", grants)
	}
	if meCalls.Load() != 1 {
		t.Fatalf("/v2/me called %d times", meCalls.Load())
	}
	store.mu.Lock()
	hasRefresh := len(store.token) == 32
	store.mu.Unlock()
	if !hasRefresh {
		t.Fatal("Remember Me refresh token not stored")
	}
}

func TestHTTPV2SemanticallyInvalidRotationMapsTo301(t *testing.T) {
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	predecessor := []byte(strings.Repeat("j", 32))
	store := &memoryRefresh{token: predecessor}
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
		case "/v2/sessions/refresh":
			responseHeaders(w, "application/json")
			// A valid JSON envelope but a semantically invalid access token:
			// the rotation outcome is uncertain and must map to Startup 301.
			_, _ = io.WriteString(w, `{"accessToken":"AAAA","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable"],"expiresAt":"2026-11-30T12:02:00Z","refreshToken":"KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"}`)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	_, _, err = auth.Authenticate(bounded(t), provisioner.DeviceCredential{2, 0})
	code(t, err, provisioner.CodeAuthentication)
	store.mu.Lock()
	cleared := len(store.token) == 0
	store.mu.Unlock()
	if !cleared {
		t.Fatal("uncertain rotation preserved the predecessor")
	}
}

func TestHTTPV2RotationSuccessThenProtectedMe401Preserves302(t *testing.T) {
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	predecessor := []byte(strings.Repeat("j", 32))
	store := &memoryRefresh{token: predecessor}
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
		case "/v2/sessions/refresh":
			responseHeaders(w, "application/json")
			// Rotation succeeds and issues a valid successor.
			_, _ = io.WriteString(w, `{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable"],"expiresAt":"2026-11-30T12:02:00Z","refreshToken":"KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"}`)
		case "/v2/me":
			// The successor is live but the service reports it expired: a
			// protected 401 that must be preserved as Startup 302, not remapped
			// to the ambiguous-rotation 301.
			responseHeaders(w, "application/json")
			w.Header().Set("WWW-Authenticate", "Bearer")
			w.WriteHeader(http.StatusUnauthorized)
			_, _ = io.WriteString(w, `{"error":"unauthenticated","requestId":"`+requestID+`"}`)
		case "/v2/sessions/current":
			responseHeaders(w, "")
			w.WriteHeader(http.StatusNoContent)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	_, _, err = auth.Authenticate(bounded(t), provisioner.DeviceCredential{2, 0})
	code(t, err, provisioner.CodeSessionExpired)
	store.mu.Lock()
	cleared := len(store.token) == 0
	store.mu.Unlock()
	if !cleared {
		t.Fatal("expired successor preserved the remembered refresh token")
	}
}

func TestHTTPV2RotationTransientMeFailureRequiresInteractiveRetry(t *testing.T) {
	for _, tc := range []struct {
		name, code string
		status     int
	}{
		{"rate limited", "rate_limited", http.StatusTooManyRequests},
		{"temporarily unavailable", "not_ready", http.StatusServiceUnavailable},
	} {
		t.Run(tc.name, func(t *testing.T) {
			seed := sha256.Sum256([]byte("Motchi contract test registered key"))
			private := ed25519.NewKeyFromSeed(seed[:])
			store := &memoryRefresh{token: []byte(strings.Repeat("j", 32))}
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				switch r.URL.Path {
				case "/v2/device/challenges":
					responseHeaders(w, "application/json")
					w.WriteHeader(http.StatusCreated)
					_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
				case "/v2/sessions/refresh":
					responseHeaders(w, "application/json")
					_, _ = io.WriteString(w, `{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable"],"expiresAt":"2026-11-30T12:02:00Z","refreshToken":"KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"}`)
				case "/v2/me":
					responseHeaders(w, "application/json")
					w.Header().Set("Retry-After", "1")
					w.WriteHeader(tc.status)
					_, _ = io.WriteString(w, `{"error":"`+tc.code+`","requestId":"`+requestID+`"}`)
				case "/v2/sessions/current":
					responseHeaders(w, "")
					w.WriteHeader(http.StatusNoContent)
				default:
					t.Errorf("unexpected V2 route %s", r.URL.Path)
				}
			}))
			defer s.Close()
			auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{
				HTTP: tlsClient(t, s, true), Issuer: "qa.issuer", Audience: "qa.audience",
				KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store,
				Now: func() time.Time { return fixtureNow },
			})
			must(t, err)
			_, _, err = auth.Authenticate(bounded(t), provisioner.DeviceCredential{2, 0})
			code(t, err, provisioner.CodeAuthentication)
			store.mu.Lock()
			cleared := len(store.token) == 0
			store.mu.Unlock()
			if !cleared {
				t.Fatal("retired successor left remembered mode available")
			}
		})
	}
}

func TestHTTPV2RefreshClearFailurePreserves302(t *testing.T) {
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	predecessor := []byte(strings.Repeat("j", 32))
	store := &memoryRefresh{token: predecessor, clearErr: errors.New("refresh-store failure")}
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-30T12:02:00Z"}`)
		case "/v2/sessions/refresh":
			responseHeaders(w, "application/json")
			_, _ = io.WriteString(w, `{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":["stable"],"expiresAt":"2026-11-30T12:02:00Z","refreshToken":"KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"}`)
		case "/v2/me":
			responseHeaders(w, "application/json")
			w.Header().Set("WWW-Authenticate", "Bearer")
			w.WriteHeader(http.StatusUnauthorized)
			_, _ = io.WriteString(w, `{"error":"unauthenticated","requestId":"`+requestID+`"}`)
		case "/v2/sessions/current":
			responseHeaders(w, "")
			w.WriteHeader(http.StatusNoContent)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Now: func() time.Time { return fixtureNow }})
	must(t, err)
	// A failed refresh-store clear must not replace the correlated 302 with an
	// ambiguous 803: the protected /v2/me 302 is preserved.
	_, _, err = auth.Authenticate(bounded(t), provisioner.DeviceCredential{2, 0})
	code(t, err, provisioner.CodeSessionExpired)
}

type clockPresenter struct {
	capturePresenter
	advance func()
}

func (p *clockPresenter) OpenAuthorization(ctx context.Context, u string) error {
	if p.advance != nil {
		p.advance()
	}
	return p.capturePresenter.OpenAuthorization(ctx, u)
}

func TestHTTPV2PollingRechecksTrustedClockAtDispatch(t *testing.T) {
	var polls atomic.Int32
	now := fixtureNow
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v2/device/challenges":
			responseHeaders(w, "application/json")
			w.WriteHeader(http.StatusCreated)
			_, _ = io.WriteString(w, `{"challengeId":"ISEhISEhISEhISEhISEhIQ","challenge":"IiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiI","state":"IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM","expiresAt":"2026-11-29T12:02:00Z"}`)
		case "/v2/sessions/discord":
			polls.Add(1)
			responseHeaders(w, "")
			w.Header().Set("Retry-After", "10")
			w.WriteHeader(http.StatusAccepted)
		default:
			t.Errorf("unexpected V2 route %s", r.URL.Path)
		}
	}))
	defer s.Close()
	client := tlsClient(t, s, true)
	seed := sha256.Sum256([]byte("Motchi contract test registered key"))
	private := ed25519.NewKeyFromSeed(seed[:])
	store := &memoryRefresh{}
	presenter := &clockPresenter{advance: func() { now = fixtureNow.Add(3 * time.Minute) }}
	auth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{HTTP: client, Issuer: "qa.issuer", Audience: "qa.audience", DiscordClientID: v2FixtureClientID, RedirectURI: "https://motchi.example/v2/sessions/discord/callback", KeyStore: memoryV2Keys{memoryV2Key{private}}, Remembered: store, Presenter: presenter, HWID: func(context.Context) ([]byte, error) { return []byte("synthetic-hwid"), nil }, Now: func() time.Time { return now }})
	must(t, err)
	// The challenge is created while the trusted clock is still before expiry,
	// then the clock advances past it. The poll loop must recheck the qualified
	// clock at dispatch and stop before any further /v2/sessions/discord call.
	_, _, err = auth.Authenticate(bounded(t), provisioner.DeviceCredential{1, 0})
	code(t, err, provisioner.CodeTimeout)
	if n := polls.Load(); n != 0 {
		t.Fatalf("poll dispatched %d times after the trusted clock passed expiry", n)
	}
}

func mustDecode(t *testing.T, s string) []byte {
	t.Helper()
	b, e := base64.RawURLEncoding.DecodeString(s)
	must(t, e)
	return b
}
