package service_test

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

const (
	qaRefresh = "/v2/sessions/refresh"
	qaMe      = "/v2/me"
	qaCurrent = "/v2/sessions/current"
	qaAdmin   = "/v2/admin/accounts/" + qaAccount + "/"
	qaOther   = "987654321098765432"
	qaReason  = `{"reason":"QA support ticket"}`
)

type authTest struct {
	*browserTest
	sequence int
}

func newAuthTest(t *testing.T) *authTest { return &authTest{browserTest: newBrowserTest(t, false)} }

func qaDeviceKey(other bool) ed25519.PrivateKey {
	label := "A3 disposable test device"
	if other {
		label = "A4 distinct disposable device"
	}
	seed := sha256.Sum256([]byte(label))
	return ed25519.NewKeyFromSeed(seed[:])
}

func (h *authTest) interactive(remember bool, which string) *httptest.ResponseRecorder {
	h.t.Helper()
	h.sequence++
	start := fmt.Sprintf("%012d", h.sequence)
	identity := h.discord.identify
	account, hwid := qaAccount, "qa-disposable-hwid"
	if which == "admin" || which == "upper-id" {
		account = qaOther
		if which == "upper-id" {
			account = "18446744073709551615"
			h.discord.members[account] = true
		}
		h.discord.roles[account] = []string{"4"}
		h.discord.identify = func(context.Context, string) (svc.DiscordIdentity, error) {
			return svc.DiscordIdentity{UserID: account, Username: qaUsername}, nil
		}
	}
	defer func() { h.discord.identify = identity }()
	if which == "rebind" {
		hwid = "qa-replacement-hwid"
	}
	key := qaDeviceKey(which == "wrong-key" || which == "admin")
	body := jsonText(map[string]string{"operation": "discord", "devicePublicKey": b64(key.Public().(ed25519.PublicKey)),
		"pkceChallenge": sha64(qaVerifier), "browserStartCommitment": sha64("MOTCHI-DISCORD-START-V2:" + start),
		"browserConfirmCommitment": sha64("MOTCHI-DISCORD-CONFIRM-V2:" + qaConfirmCode)})
	w := h.request("POST", qaChallenge, body, "")
	h.check(w, 201)
	c := dto[testClaim](h.t, w)
	c.key, c.verifier, c.start, c.confirm = key, qaVerifier, start, qaConfirmCode
	h.bind(&c, c.start, 303)
	h.callback(&c, "fixture-oauth", c.cookie)
	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), 200)
	poll := h.proof(&c, &remember, false)
	poll["hwidSignal"] = hwid
	h.check(h.request("POST", qaPoll, jsonText(poll), ""), 202)
	c.token = h.view(c.cookie, account)
	h.check(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+account, c.cookie), 204)
	return h.request("POST", qaPoll, jsonText(poll), "")
}

func (h *authTest) issueSession(remember bool, device string) svc.AuthResult {
	h.t.Helper()
	w := h.interactive(remember, device)
	h.check(w, 201)
	s := dto[svc.AuthResult](h.t, w)
	h.sessionShape(w, remember)
	return s
}

func (h *authTest) sessionShape(w *httptest.ResponseRecorder, remember bool) {
	h.t.Helper()
	s := dto[svc.AuthResult](h.t, w)
	fields := dto[map[string]any](h.t, w)
	if len(fields) != 5+map[bool]int{true: 1}[remember] || len(decodedBrowser(h.t, s.AccessToken)) != 32 ||
		(remember && len(decodedBrowser(h.t, s.RefreshToken)) != 32) || (!remember && s.RefreshToken != "") ||
		len(s.Device) != 32 || s.Entitlements == nil || s.ExpiresAt.IsZero() ||
		fields["expiresAt"] != s.ExpiresAt.UTC().Format(time.RFC3339) {
		h.t.Fatal("response differs from the closed V2 Session schema")
	}
}

func (h *authTest) refreshChallenge(key ed25519.PrivateKey) testClaim {
	h.t.Helper()
	w := h.request("POST", qaChallenge, jsonText(map[string]string{"operation": "refresh",
		"devicePublicKey": b64(key.Public().(ed25519.PublicKey))}), "")
	h.check(w, 201)
	return dto[testClaim](h.t, w)
}

func (h *authTest) refreshProof(c testClaim, token string, key ed25519.PrivateKey) proofGolden {
	h.t.Helper()
	digest := sha256.Sum256(decodedBrowser(h.t, token))
	p := proofGolden{Issuer: h.cfg.ProofIssuer, Audience: h.cfg.ProofAudience, Operation: "refresh",
		ID: c.ID, Nonce: c.Nonce, State: c.State, Expiry: c.Expiry, Context: b64(digest[:]),
		Ed25519Public: b64(key.Public().(ed25519.PublicKey))}
	p.Signature = b64(ed25519.Sign(key, proofMessage(h.t, p)))
	return p
}

func refreshWire(p proofGolden, token string) string {
	return jsonText(map[string]string{"refreshToken": token, "challengeId": p.ID, "state": p.State, "deviceProof": p.Signature})
}

func (h *authTest) refreshBody(token string, key ed25519.PrivateKey) string {
	h.t.Helper()
	return refreshWire(h.refreshProof(h.refreshChallenge(key), token, key), token)
}

func (h *authTest) refresh(token string) *httptest.ResponseRecorder {
	h.t.Helper()
	return h.request("POST", qaRefresh, h.refreshBody(token, qaDeviceKey(false)), "")
}

func v2Authorization(token string) func(*http.Request) {
	return func(r *http.Request) {
		if token != "" {
			r.Header.Set("Authorization", "Bearer "+token)
		}
	}
}

func (h *authTest) protected(method, path, body, token string) *httptest.ResponseRecorder {
	return h.request(method, path, body, "", v2Authorization(token))
}

func checkV2Wire(t *testing.T, w *httptest.ResponseRecorder, status int, errorCode string, startup int) {
	t.Helper()
	if w.Code != status {
		t.Fatalf("V2 response status %d, want %d (body length %d)", w.Code, status, w.Body.Len())
	}
	id := w.Header().Get("X-Request-ID")
	if len(id) != 32 || strings.Trim(id, "0123456789abcdef") != "" || w.Header().Get("Cache-Control") != "no-store" ||
		w.Header().Get("X-Content-Type-Options") != "nosniff" {
		t.Fatal("response lacks common headers")
	}
	if status < 400 {
		if status == 204 && (w.Body.Len() != 0 || w.Header().Get("Content-Type") != "") {
			t.Fatal("204 carried a body")
		}
		return
	}
	body := dto[map[string]string](t, w)
	www := w.Header().Values("WWW-Authenticate")
	retry := w.Header().Values("Retry-After")
	if len(body) != 2 || body["requestId"] != id || errorCode != "" && body["error"] != errorCode {
		t.Fatal("closed error response differs from golden")
	}
	if body["error"] == "unauthenticated" {
		if len(www) != 1 || www[0] != "Bearer" {
			t.Fatal("protected 401 needs exactly one Bearer challenge")
		}
	} else if len(www) != 0 {
		t.Fatal("non-protected failure carried bearer challenge")
	}
	if status == 429 || status == 503 {
		if len(retry) != 1 {
			t.Fatal("expected exactly one retry hint")
		}
		n, err := strconv.Atoi(retry[0])
		if err != nil || n < 1 || n > 3600 || strconv.Itoa(n) != retry[0] {
			t.Fatal("invalid retry hint")
		}
	} else if len(retry) != 0 {
		t.Fatal("unexpected retry hint")
	}
	mapping := map[string]int{"unauthenticated": 302, "authentication_failed": 301, "forbidden": 401, "invalid_credentials": 301,
		"rate_limited": 601, "not_ready": 602, "refresh_not_committed": 602, "refresh_outcome_unknown": 301}
	if startup != 0 {
		got, ok := mapping[body["error"]]
		if !ok {
			got = 603
		}
		if got != startup {
			t.Fatalf("wire maps to Startup %d, want %d", got, startup)
		}
	}
}

func (h *authTest) restart(seconds int, known bool) {
	h.t.Helper()
	_ = h.flow.Close(h.t.Context())
	zero := 0
	h.clock.set(&seconds, &zero)
	if known {
		h.start()
		return
	}
	flow, err := svc.NewDiscordV2QAWithTime(h.cfg, h.repo, h.discord, h.transport, func() (time.Time, time.Time, time.Duration, bool) {
		return time.Time{}, time.Time{}, 0, false
	})
	if err != nil {
		h.t.Fatal(err)
	}
	h.flow = flow
	h.server.DiscordV2 = flow
}

func TestV2CompositionFailsClosedWithoutQAAcknowledgement(t *testing.T) {
	h := newAuthTest(t)
	// A non-durable repository is authorized only under MOTCHI_ENV=development
	// plus the explicit QA acknowledgement. Remove both and rebuild the flow.
	h.cfg.Environment = "production"
	h.cfg.V2QARepository = false
	flow, err := svc.NewDiscordV2QA(h.cfg, h.repo, h.discord, h.transport, h.clock.now)
	if err != nil {
		t.Fatal(err)
	}
	h.server.DiscordV2 = flow
	// V2 routes are not served; the composition fails closed with 404.
	checkV2Wire(t, h.protected("GET", qaMe, "", ""), 404, "not_found", 603)
}

func TestV2CompositionRequiresDurableOrExplicitQAWiring(t *testing.T) {
	cases := []struct {
		name     string
		env      string
		qaFlag   bool
		serverQA bool
		status   int
		errCode  string
		startup  int
	}{
		// Each gate input is exercised independently: a non-durable repository
		// is authorized only when all three (fixture wiring, development env,
		// QA acknowledgement) hold together.
		{"development-without-flag", "development", false, true, 404, "not_found", 603},
		{"production-with-flag", "production", true, true, 404, "not_found", 603},
		{"development-flag-without-wiring", "development", true, false, 503, "not_ready", 602},
		{"development-flag-with-wiring", "development", true, true, 401, "unauthenticated", 302},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			h := newAuthTest(t)
			h.cfg.Environment = tc.env
			h.cfg.V2QARepository = tc.qaFlag
			h.server.Config.ListenerMode = svc.PublicListenerV2
			h.server.Config.V2QA = tc.serverQA
			flow, err := svc.NewDiscordV2QA(h.cfg, h.repo, h.discord, h.transport, h.clock.now)
			if err != nil {
				t.Fatal(err)
			}
			h.server.DiscordV2 = flow
			response := h.protected("GET", qaMe, "", "")
			if !tc.serverQA {
				// The public listener rejects an unauthorized V2 composition before
				// the QA route envelope is built.
				expectStatus(t, response, tc.status)
				if body := dto[map[string]string](t, response); body["error"] != tc.errCode {
					t.Fatal("public composition error code differs from expected classification")
				}
				return
			}
			checkV2Wire(t, response, tc.status, tc.errCode, tc.startup)
		})
	}
}

// TestV2PublicHandlerRequiresDurability verifies the public production handler
// never honors the QA wiring: a non-durable repository is fenced (including the
// V1 release delivery surface) even when V2QA, MOTCHI_ENV=development and
// MOTCHI_V2_QA_REPOSITORY=1 all hold.
func TestV2PublicHandlerRequiresDurability(t *testing.T) {
	h := newAuthTest(t) // non-durable repo, V2QA=true, development, flag=true
	h.server.Config.ListenerMode = svc.PublicListenerV2
	for _, path := range []string{qaMe, "/v1/releases/metadata/timestamp.json"} {
		r, w := h.req("GET", path, "", "", nil)
		h.server.Handler().ServeHTTP(w, r)
		if w.Code != http.StatusServiceUnavailable {
			t.Fatalf("unauthorized V2 composition reached route dispatch for %s: status=%d body length=%d", path, w.Code, w.Body.Len())
		}
	}
}

func TestV2ListenerModeFencesLegacyBearerWhenCompositionIsMissing(t *testing.T) {
	f := setup(t)
	session := f.login(t, false)
	app := &svc.Server{Identity: f.identity, Repo: f.repository, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2}}
	r := httptest.NewRequest(http.MethodGet, "/v1/me", nil)
	r.Header.Set("Authorization", "Bearer "+session.AccessToken)
	w := httptest.NewRecorder()
	app.Handler().ServeHTTP(w, r)
	if w.Code != http.StatusServiceUnavailable {
		t.Fatalf("V2 listener with failed/nil composition dispatched legacy bearer: status=%d body length=%d", w.Code, w.Body.Len())
	}
}

func TestV2ListenerModeFencesLegacyBearerAfterNilQualifiedClockCompositionFailure(t *testing.T) {
	f := setup(t)
	session := f.login(t, false)
	h := newAuthTest(t)
	if _, err := svc.NewDiscordV2QAWithTime(h.cfg, h.repo, h.discord, h.transport, nil); !errors.Is(err, svc.ErrInvalid) {
		t.Fatalf("V2 composition accepted a nil qualified clock: %v", err)
	}
	// The failed constructor leaves no flow to act as an origin fence. The
	// explicit V2 listener mode must therefore reject the legacy bearer before
	// dispatching any V1 route.
	app := &svc.Server{Identity: f.identity, Repo: f.repository, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2}}
	r := httptest.NewRequest(http.MethodGet, "/v1/me", nil)
	r.Header.Set("Authorization", "Bearer "+session.AccessToken)
	w := httptest.NewRecorder()
	app.Handler().ServeHTTP(w, r)
	if w.Code != http.StatusServiceUnavailable {
		t.Fatalf("failed V2 composition reached legacy bearer route: status=%d body length=%d", w.Code, w.Body.Len())
	}
}

func TestV2ListenerModeFencesLegacyBearerWhenCompositionIsUnauthorized(t *testing.T) {
	f := setup(t)
	session := f.login(t, false)
	h := newAuthTest(t)
	flow, err := svc.NewDiscordV2QA(h.cfg, h.repo, h.discord, h.transport, h.clock.now)
	if err != nil {
		t.Fatal(err)
	}
	app := &svc.Server{Identity: f.identity, Repo: f.repository, DiscordV2: flow,
		Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2QA: true}}
	r := httptest.NewRequest(http.MethodGet, "/v1/me", nil)
	r.Header.Set("Authorization", "Bearer "+session.AccessToken)
	w := httptest.NewRecorder()
	app.Handler().ServeHTTP(w, r)
	if w.Code != http.StatusServiceUnavailable {
		t.Fatalf("V2 listener with unauthorized non-durable composition dispatched legacy bearer: status=%d body length=%d", w.Code, w.Body.Len())
	}
}

// TestV2ProductionConstructorRequiresDurability verifies the production
// constructor rejects a non-durable repository, and that the QA constructor
// never supplies live Discord defaults for a missing REST adapter or transport.
func TestV2ProductionConstructorRequiresDurability(t *testing.T) {
	h := newAuthTest(t)
	if _, err := svc.NewDiscordV2(h.cfg, h.repo, h.discord, h.transport, h.clock.now); !errors.Is(err, svc.ErrUnavailable) {
		t.Fatalf("production constructor accepted a non-durable repository: %v", err)
	}
	if _, err := svc.NewDiscordV2QA(h.cfg, h.repo, nil, h.transport, h.clock.now); !errors.Is(err, svc.ErrInvalid) {
		t.Fatalf("QA constructor supplied a live REST adapter for nil: %v", err)
	}
	if _, err := svc.NewDiscordV2QA(h.cfg, h.repo, h.discord, nil, h.clock.now); !errors.Is(err, svc.ErrInvalid) {
		t.Fatalf("QA constructor supplied a live transport for nil: %v", err)
	}
	if _, err := svc.NewDiscordV2QAWithTime(h.cfg, h.repo, h.discord, h.transport, nil); !errors.Is(err, svc.ErrInvalid) {
		t.Fatalf("QA constructor accepted a nil qualified clock: %v", err)
	}
}

func TestV2AuthPolicyGoldens(t *testing.T) {
	goldens := loadBrowserGolden[struct {
		Auth []struct {
			Name  string
			Steps [][]any
		}
	}](t, "policy")
	for _, v := range goldens.Auth {
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			admin := ""
			access, refresh := map[string]string{}, map[string]string{}
			serial, elapsed := 0, 0
			prepared := ""
			for _, step := range v.Steps {
				action, value, want := step[0].(string), step[1].(string), int(step[2].(float64))
				var w *httptest.ResponseRecorder
				switch action {
				case "interactive-on", "interactive-off":
					w = h.interactive(action == "interactive-on", value)
				case "refresh":
					if prepared != "" {
						w = h.request("POST", qaRefresh, prepared, "")
						prepared = ""
					} else {
						w = h.refresh(refresh[value])
					}
				case "me":
					w = h.protected("GET", qaMe, "", access[value])
				case "revoke":
					w = h.protected("DELETE", qaCurrent, "", access[value])
				case "reset", "device-revoke", "disable":
					token := access["a1"]
					if value == "admin" {
						if admin == "" {
							admin = h.issueSession(false, "admin").AccessToken
						}
						token = admin
					}
					path := map[string]string{"reset": "devices/hwid-reset", "device-revoke": "devices/revoke", "disable": "disable"}[action]
					w = h.protected("POST", qaAdmin+path, qaReason, token)
				case "set-time":
					n, _ := strconv.Atoi(value)
					elapsed = n
					h.clock.set(&n, &n)
					if n == 120 && access["a1"] != "" {
						checkV2Wire(t, h.protected("GET", qaMe, "", access["a1"]), 200, "", 0)
					}
				case "restart":
					n, err := strconv.Atoi(value)
					if err != nil {
						prepared = h.refreshBody(refresh["r1"], qaDeviceKey(false))
					} else {
						elapsed = n
					}
					h.restart(elapsed, err == nil)
				case "grant":
					h.discord.members[qaAccount] = value == "on"
				case "provider":
					if value == "down" {
						h.discord.check = func(context.Context, string) error { return svc.ErrUnavailable }
					} else {
						h.discord.check = nil
					}
				default:
					t.Fatalf("unhandled auth fixture step %s", action)
				}
				if w == nil {
					continue
				}
				checkV2Wire(t, w, want, "", 0)
				if want == 201 || want == 200 && action == "refresh" {
					serial++
					out := dto[svc.AuthResult](t, w)
					access["a"+strconv.Itoa(serial)] = out.AccessToken
					refresh["r"+strconv.Itoa(serial)] = out.RefreshToken
				}
			}
		})
	}
}
