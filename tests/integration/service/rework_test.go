package service_test

import (
	"bufio"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"runtime"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

const testBound = 5 * time.Second

func receive[T any](t *testing.T, c <-chan T) T {
	t.Helper()
	select {
	case value := <-c:
		return value
	case <-time.After(testBound):
		t.Fatal("fixture did not complete within the test deadline")
		var zero T
		return zero
	}
}

func request(ctx context.Context, handler http.Handler, method, path, body, token, source string) *httptest.ResponseRecorder {
	r := httptest.NewRequest(method, path, strings.NewReader(body)).WithContext(ctx)
	r.RemoteAddr = source + ":10000"
	if body != "" {
		r.Header.Set("Content-Type", "application/json")
	}
	if token != "" {
		r.Header.Set("Authorization", "Bearer "+token)
	}
	w := httptest.NewRecorder()
	handler.ServeHTTP(w, r)
	return w
}

func expectStatus(t *testing.T, r *httptest.ResponseRecorder, want int) {
	t.Helper()
	if r.Code != want {
		t.Fatalf("response status %d, want %d", r.Code, want)
	}
}

func dto[T any](t *testing.T, response *httptest.ResponseRecorder) T {
	t.Helper()
	var result T
	if err := json.Unmarshal(response.Body.Bytes(), &result); err != nil {
		t.Fatal("invalid JSON fixture response")
	}
	return result
}

func encode(t *testing.T, fields map[string]any) string {
	t.Helper()
	b, err := json.Marshal(fields)
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func loginRequest(c svc.Challenge, key ed25519.PrivateKey, signal string) svc.LoginRequest {
	return svc.LoginRequest{
		Code: "valid-code", Verifier: strings.Repeat("v", 43), ChallengeID: c.ID, State: c.State,
		PublicKey:  base64.RawURLEncoding.EncodeToString(key.Public().(ed25519.PublicKey)),
		Proof:      base64.RawURLEncoding.EncodeToString(ed25519.Sign(key, c.Nonce)),
		HWIDSignal: signal, Source: "192.0.2.1",
	}
}

func issueChallenge(t *testing.T, f fixture) svc.Challenge {
	t.Helper()
	c, err := f.identity.IssueChallenge(t.Context())
	if err != nil {
		t.Fatal(err)
	}
	return c
}

func refreshProof(c svc.Challenge, key ed25519.PrivateKey) string {
	return base64.RawURLEncoding.EncodeToString(ed25519.Sign(key, c.Nonce))
}

func httpChallenge(t *testing.T, h http.Handler, source string) svc.Challenge {
	t.Helper()
	w := request(t.Context(), h, "POST", "/v2/device/challenges", "", "", source)
	expectStatus(t, w, 201)
	result := dto[struct {
		ID    string `json:"challengeId"`
		Nonce string `json:"challenge"`
		State string `json:"state"`
	}](t, w)
	nonce, err := base64.RawURLEncoding.DecodeString(result.Nonce)
	if err != nil || len(nonce) != 32 {
		t.Fatal("malformed challenge")
	}
	return svc.Challenge{ID: result.ID, Nonce: nonce, State: result.State}
}

func httpLoginBody(t *testing.T, c svc.Challenge, key ed25519.PrivateKey, code string, remember bool) string {
	t.Helper()
	in := loginRequest(c, key, "bound-signal")
	return encode(t, map[string]any{
		"authorizationCode": code, "pkceVerifier": in.Verifier, "challengeId": c.ID, "state": c.State,
		"devicePublicKey": in.PublicKey, "deviceProof": in.Proof, "hwidSignal": in.HWIDSignal, "remember": remember,
	})
}

func secondDevice(t *testing.T, f fixture, role string) ed25519.PrivateKey {
	t.Helper()
	f.provider.mu.Lock()
	f.provider.members["discord-user-2"] = true
	f.provider.roles["discord-user-2"] = []string{role}
	f.provider.mu.Unlock()
	_, key, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return key
}

func TestColdTUFRefreshSurvivesConcurrentSourceAndAccountPressure(t *testing.T) {
	f := setup(t)
	cold := f.login(t, false)
	input := loginRequest(issueChallenge(t, f), secondDevice(t, f, "beta-role"), "other-signal")
	input.Code = "other-code"
	hot, err := f.identity.Login(t.Context(), input)
	if err != nil {
		t.Fatal(err)
	}
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("fixture inventory bytes")
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	h := publicV1Handler(&svc.Server{Identity: f.identity, Inventory: inv})
	stalled, proceed := make(chan struct{}), make(chan struct{})
	var first atomic.Bool
	f.provider.check = func(ctx context.Context, id string) error {
		if id != hot.Account || !first.CompareAndSwap(false, true) {
			return nil
		}
		close(stalled)
		select {
		case <-proceed:
			return nil
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	hotResult := make(chan int, 1)
	go func() {
		hotResult <- request(t.Context(), h, "GET", target, "", hot.AccessToken, "198.51.100.2").Code
	}()
	receive(t, stalled)
	for i := 1; i < 32; i++ {
		expectStatus(t, request(t.Context(), h, "GET", target, "", hot.AccessToken, "198.51.100.2"), 200)
	}
	// A different source cannot bypass the account budget.
	expectStatus(t, request(t.Context(), h, "GET", target, "", hot.AccessToken, "198.51.100.3"), 429)
	for i := 0; i < 96; i++ {
		expectStatus(t, request(t.Context(), h, "GET", target, "", "", "198.51.100.4"), 401)
	}
	// Bearer-miss exhaustion does not debit the successful delivery buckets.
	expectStatus(t, request(t.Context(), h, "GET", target, "", cold.AccessToken, "198.51.100.4"), 200)
	for _, name := range []string{"2.root.json", "timestamp.json", "2.snapshot.json", "2.targets.json", "2.beta.json"} {
		w := request(t.Context(), h, "GET", "/v1/releases/metadata/"+name, "", cold.AccessToken, "198.51.100.1")
		expectStatus(t, w, 200)
		if w.Body.String() != "fixture inventory bytes" {
			t.Fatal("metadata bytes changed")
		}
	}
	w := request(t.Context(), h, "GET", target, "", cold.AccessToken, "198.51.100.1")
	expectStatus(t, w, 200)
	if w.Body.String() != "fixture inventory bytes" || w.Header().Get("Cache-Control") != "no-store" {
		t.Fatal("cold download did not return the fresh, exact artifact")
	}
	close(proceed)
	if receive(t, hotResult) != 200 {
		t.Fatal("held request did not complete")
	}
}

func TestRejectedTrafficSkipsInventoryAndTransactionalAudit(t *testing.T) {
	f := setup(t)
	r := &auditTrap{repo: f.repository}
	f.identity.Repo = r
	inv := &inventory{channel: svc.Stable}
	inv.makeBlob("private target")
	events := make(chan svc.RequestEvent, 1)
	h := publicV1Handler(&svc.Server{Identity: f.identity, Repo: r, Inventory: inv, Config: svc.ServerConfig{Telemetry: events}})
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	w := request(t.Context(), h, "GET", target, "", "", "198.51.100.5")
	expectStatus(t, w, 401)
	// A full telemetry buffer does not impose backpressure on another denial.
	expectStatus(t, request(t.Context(), h, "GET", target, "", "", "198.51.100.5"), 401)
	if inv.targetCalls.Load() != 0 || inv.opens.Load() != 0 || r.calls.Load() != 0 {
		t.Fatal("unauthenticated requests touched inventory or transactional audit")
	}
	event := receive(t, events)
	errorBody := dto[map[string]string](t, w)
	if event.Route != "release_target" || event.Status != 401 || len(event.RequestID) != 32 || event.RequestID != errorBody["requestId"] || event.RequestID != w.Header().Get("X-Request-ID") {
		t.Fatal("sanitized request ID did not join telemetry and denial")
	}
	t.Logf("sanitized join id=%s route=%s status=%d", event.RequestID, event.Route, event.Status)
}

type auditTrap struct {
	*repo
	calls atomic.Int32
}

func (r *auditTrap) AuditEvent(context.Context, string, string, string, string) error {
	r.calls.Add(1)
	return svc.ErrUnavailable
}

func TestAuthorizeRevalidatesAfterBlockingMembership(t *testing.T) {
	f := setup(t)
	out := f.login(t, false)
	f.provider.check = func(context.Context, string) error {
		f.time.Advance(5 * time.Minute)
		return nil
	}
	if _, _, _, err := f.identity.Authorize(t.Context(), out.AccessToken, nil); err != svc.ErrUnauth {
		t.Fatalf("access expiry during Discord membership check: %v", err)
	}
}

func TestDeliveryRevalidatesAfterFinalProviderAndInventoryGuard(t *testing.T) {
	for _, mode := range []string{"expiry", "revocation", "inventory-change", "guard-revocation"} {
		t.Run(mode, func(t *testing.T) {
			f := setup(t)
			out := f.login(t, false)
			inv := &inventory{channel: svc.Beta}
			inv.makeBlob("private target body")
			target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
			h := publicV1Handler(&svc.Server{Identity: f.identity, Inventory: inv})
			token, _ := base64.RawURLEncoding.DecodeString(out.AccessToken)
			digest := sha256.Sum256(token)
			revoke := func() { _ = f.repository.RevokeSession(t.Context(), digest[:]) }
			calls := 0
			f.provider.check = func(context.Context, string) error {
				calls++
				if calls == 2 {
					switch mode {
					case "expiry":
						f.time.Advance(5 * time.Minute)
					case "revocation":
						revoke()
					case "inventory-change":
						inv.active.Store(false)
					}
				}
				return nil
			}
			if mode == "guard-revocation" {
				inv.beforeCommit = revoke
			}
			w := request(t.Context(), h, "GET", target, "", out.AccessToken, "198.51.100.5")
			want := 401
			if mode == "inventory-change" {
				want = 503
			}
			expectStatus(t, w, want)
			if calls != 2 || inv.opens.Load() != 1 || strings.Contains(w.Body.String(), "private target body") {
				t.Fatal("test missed the final delivery check or returned protected bytes")
			}
		})
	}
}

func TestHWIDOmissionAndWrongKeyCannotConsumeAdminReset(t *testing.T) {
	f := setup(t)
	live := f.login(t, true)
	ctx := t.Context()
	if _, err := f.identity.Login(ctx, loginRequest(issueChallenge(t, f), f.private, "")); err != svc.ErrForbidden {
		t.Fatalf("omitted registered signal: %v", err)
	}
	account, err := f.repository.AccountByDiscord(ctx, live.Account)
	if err != nil {
		t.Fatal(err)
	}
	decision := svc.SupportDecision{Reference: strings.Repeat("ab", 16), Generation: uint64(account.Epoch), ExpiresAt: time.Now().Add(time.Minute)}
	rawToken, err := base64.RawURLEncoding.Strict().DecodeString(live.AccessToken)
	if err != nil {
		t.Fatal(err)
	}
	actorDigest := sha256.Sum256(rawToken)
	if err := f.repository.ResetHWID(ctx, live.Account, live.Account, "approved device reset", uint64(account.Epoch), decision, actorDigest[:]); err != nil {
		t.Fatal(err)
	}
	if _, _, _, err := f.identity.Authorize(ctx, live.AccessToken, nil); err != svc.ErrUnauth {
		t.Fatalf("pre-reset session still live: %v", err)
	}
	c := issueChallenge(t, f)
	if _, err := f.identity.RefreshSession(ctx, live.RefreshToken, c.ID, c.State, refreshProof(c, f.private)); err != svc.ErrUnauth {
		t.Fatalf("pre-reset Remember Me still live: %v", err)
	}
	wrongKey := secondDevice(t, f, "customer-role")
	if _, err := f.identity.Login(ctx, loginRequest(issueChallenge(t, f), wrongKey, "other-signal")); err != svc.ErrForbidden {
		t.Fatalf("wrong key attempted rebind: %v", err)
	}
	d, err := f.repository.DeviceByAccount(ctx, live.Account)
	if err != nil || !d.HWIDResetPending || d.HWIDSignal != "" {
		t.Fatal("wrong key consumed the permitted rebind")
	}
	if _, err = f.identity.Login(ctx, loginRequest(issueChallenge(t, f), f.private, "")); err != svc.ErrForbidden {
		t.Fatalf("signal-less reset attempt: %v", err)
	}
	f.loginWithSignal(t, false, "replacement-signal")
}

func TestInteractiveRememberReplacesExpiredGeneration(t *testing.T) {
	f := setup(t)
	old := f.login(t, true)
	f.time.Advance(30 * 24 * time.Hour)
	newSession := f.login(t, true)
	raw, _ := base64.RawURLEncoding.DecodeString(old.RefreshToken)
	digest := sha256.Sum256(raw)
	row, _, _, err := f.repository.Refresh(t.Context(), digest[:])
	if err != nil || !row.Revoked || old.RefreshToken == newSession.RefreshToken {
		t.Fatal("interactive login did not retire the expired occupied slot")
	}
	c := issueChallenge(t, f)
	if _, err = f.identity.RefreshSession(t.Context(), newSession.RefreshToken, c.ID, c.State, refreshProof(c, f.private)); err != nil {
		t.Fatal(err)
	}
}

func TestIssuanceRacesEnforceAccessCapAndSingleRefreshWinner(t *testing.T) {
	for _, rotation := range []bool{false, true} {
		t.Run(fmt.Sprintf("rotation-%t", rotation), func(t *testing.T) {
			f := setup(t)
			base := f.login(t, true)
			challenges := []svc.Challenge{issueChallenge(t, f), issueChallenge(t, f), issueChallenge(t, f), issueChallenge(t, f)}
			start := make(chan struct{})
			results := make(chan error, len(challenges))
			for _, c := range challenges {
				go func(c svc.Challenge) {
					<-start
					if rotation {
						_, err := f.identity.RefreshSession(t.Context(), base.RefreshToken, c.ID, c.State, refreshProof(c, f.private))
						results <- err
					} else {
						_, err := f.identity.Login(t.Context(), loginRequest(c, f.private, "bound-signal"))
						results <- err
					}
				}(c)
			}
			close(start)
			want, rejected := 2, svc.ErrCapacity
			if rotation {
				want, rejected = 1, svc.ErrUnauth
			}
			n := 0
			for range challenges {
				if err := receive(t, results); err == nil {
					n++
				} else if err != rejected {
					t.Fatalf("unexpected race result: %v", err)
				}
			}
			if n != want {
				t.Fatalf("%d winners, want %d", n, want)
			}
		})
	}
}

type v1FixtureLogin struct{ result svc.AuthResult }

func (f v1FixtureLogin) LoginV1(_ context.Context, username, password string) (svc.V1Session, error) {
	if username != "fixture" || password != "test-only" {
		return svc.V1Session{}, svc.ErrUnauth
	}
	return svc.V1Session{AccessToken: f.result.AccessToken, V1Me: svc.V1Me{
		Account: f.result.Account, Entitlements: f.result.Entitlements, ExpiresAt: f.result.ExpiresAt,
	}}, nil
}

func TestHTTPProtectedRoutesAndLiveAuditJoin(t *testing.T) {
	f := setup(t)
	adminKey := secondDevice(t, f, "admin-role")
	events := make(chan svc.RequestEvent, 64)
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("fixture payload")
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	app := &svc.Server{Identity: f.identity, Inventory: inv,
		Admin: &svc.AdminService{Identity: f.identity, Repo: f.repository, SupportVerifier: &svc.StaticSupportVerifier{Allowed: map[string]bool{"discord-user-1": true}}}, Config: svc.ServerConfig{Telemetry: events}}
	h := app.FixtureHandler()
	ctx := t.Context()
	const source = "198.51.100.20"
	run := func(method, path, body, token string, status int) *httptest.ResponseRecorder {
		t.Helper()
		w := request(ctx, h, method, path, body, token, source)
		expectStatus(t, w, status)
		return w
	}
	c := httpChallenge(t, h, source)
	loginBody := httpLoginBody(t, c, f.private, "valid-code", true)
	live := dto[svc.AuthResult](t, run("POST", "/v2/sessions/discord", loginBody, "", 201))
	if len(live.AccessToken) != 43 || len(live.RefreshToken) != 43 || live.Device == "" {
		t.Fatal("successful route did not issue device and tokens")
	}
	run("POST", "/v2/sessions/discord", loginBody, "", 401)
	c = httpChallenge(t, h, source)
	refreshBody := func(token string, c svc.Challenge) string {
		return encode(t, map[string]any{"refreshToken": token, "challengeId": c.ID, "state": c.State, "deviceProof": refreshProof(c, f.private)})
	}
	rotated := dto[svc.AuthResult](t, run("POST", "/v2/sessions/refresh", refreshBody(live.RefreshToken, c), "", 200))
	run("POST", "/v2/sessions/refresh", refreshBody(live.RefreshToken, httpChallenge(t, h, source)), "", 401)
	if len(rotated.RefreshToken) != 43 || rotated.RefreshToken == live.RefreshToken {
		t.Fatal("refresh route did not rotate credentials")
	}
	c = httpChallenge(t, h, source)
	admin := dto[svc.AuthResult](t, run("POST", "/v2/sessions/discord", httpLoginBody(t, c, adminKey, "other-code", false), "", 201))
	base := "/v2/admin/accounts/" + live.Account
	adminBase := "/v2/admin/accounts/" + admin.Account
	const reason = `{"reason":"approved fixture request"}`
	for _, route := range []struct{ method, path, body string }{
		{"GET", "/v1/me", ""}, {"DELETE", "/v1/sessions/current", ""}, {"GET", "/v1/releases/metadata/timestamp.json", ""},
		{"GET", target, ""}, {"DELETE", "/v2/sessions/current", ""}, {"GET", "/v2/startup/check/beta", ""},
		{"GET", base + "/devices", ""}, {"POST", base + "/devices/hwid-reset", reason},
		{"POST", base + "/devices/revoke", reason}, {"POST", adminBase + "/disable", reason},
	} {
		w := run(route.method, route.path, route.body, "", 401)
		if w.Header().Get("WWW-Authenticate") != "Bearer" {
			t.Fatal("missing V1 bearer challenge")
		}
	}
	me := dto[map[string]json.RawMessage](t, run("GET", "/v1/me", "", live.AccessToken, 200))
	if len(me) != 3 || me["account"] == nil || me["expiresAt"] == nil || me["entitlements"] == nil {
		t.Fatal("frozen Me shape changed")
	}
	run("GET", "/v2/startup/check/beta", "", live.AccessToken, 200)
	run("GET", "/v2/startup/check/dev", "", live.AccessToken, 403)
	run("GET", "/v1/releases/metadata/timestamp.json", "", live.AccessToken, 200)
	run("GET", target, "", live.AccessToken, 200)
	run("GET", base+"/devices", "", live.AccessToken, 403)
	run("POST", base+"/devices/hwid-reset", reason, live.AccessToken, 403)
	run("POST", base+"/devices/revoke", reason, live.AccessToken, 403)
	run("POST", adminBase+"/disable", reason, live.AccessToken, 403)
	devices := run("GET", base+"/devices", "", admin.AccessToken, 200)
	if strings.Contains(devices.Body.String(), "publicKey") || strings.Contains(devices.Body.String(), "hwidSignal") {
		t.Fatal("admin route disclosed device material")
	}
	run("DELETE", "/v1/sessions/current", "", rotated.AccessToken, 204)
	run("GET", "/v1/me", "", rotated.AccessToken, 401)
	c = httpChallenge(t, h, source)
	fresh := dto[svc.AuthResult](t, run("POST", "/v2/sessions/discord", httpLoginBody(t, c, f.private, "valid-code", false), "", 201))
	run("DELETE", "/v2/sessions/current", "", fresh.AccessToken, 204)
	run("GET", "/v2/startup/check/beta", "", fresh.AccessToken, 401)
	reset := run("POST", base+"/devices/hwid-reset", reason, admin.AccessToken, 204)
	run("GET", "/v1/me", "", live.AccessToken, 401)
	id := reset.Header().Get("X-Request-ID")
	found := false
	for len(events) > 0 {
		event := <-events
		if event.RequestID == id {
			found = event.Route == "admin" && event.Status == 204
		}
	}
	if !found || len(f.repository.auditIDs) != 1 || f.repository.auditIDs[0] != id {
		t.Fatal("admin transaction did not join the response and sanitized event")
	}
	t.Logf("sanitized join id=%s route=admin status=204 audit=device.hwid_reset", id)
	// A valid new binding must exist before the device revocation check.
	rebound := f.loginWithSignal(t, false, "new-signal")
	run("GET", "/v1/me", "", rebound.AccessToken, 200)
	run("POST", base+"/devices/revoke", reason, admin.AccessToken, 204)
	run("GET", "/v1/me", "", rebound.AccessToken, 401)
	run("GET", "/v1/me", "", admin.AccessToken, 200)
	run("POST", adminBase+"/disable", reason, admin.AccessToken, 204)
	run("GET", "/v1/me", "", admin.AccessToken, 401)
}

func TestFrozenV1FixtureLoginAndExactSchema(t *testing.T) {
	f := setup(t)
	app := &svc.Server{Identity: f.identity, V1LoginFixture: v1FixtureLogin{f.login(t, false)}}
	body := `{"username":"fixture","password":"test-only"}`
	const source = "198.51.100.25"
	run := func(h http.Handler, body string, status int) *httptest.ResponseRecorder {
		w := request(t.Context(), h, "POST", "/v1/sessions", body, "", source)
		expectStatus(t, w, status)
		return w
	}
	run(publicV1Handler(app), body, 503)
	h := app.FixtureHandler()
	valid := dto[map[string]json.RawMessage](t, run(h, body, 201))
	if len(valid) != 4 || valid["accessToken"] == nil || valid["account"] == nil || valid["expiresAt"] == nil || valid["entitlements"] == nil {
		t.Fatal("fixture changed the frozen Session shape")
	}
	wrong := dto[map[string]string](t, run(h, `{"username":"fixture","password":"wrong"}`, 401))
	if wrong["error"] != "invalid_credentials" {
		t.Fatal("frozen login error changed")
	}
}

func TestOneCPUConcurrentLoginQuotaOverloadAndRecovery(t *testing.T) {
	previous := runtime.GOMAXPROCS(1)
	defer runtime.GOMAXPROCS(previous)
	f := setup(t)
	f.identity.Config.Admission = svc.NewAdmission(svc.AdmissionConfig{PerAlias: 1, PerAccount: 1, PerSource: 20, Shared: 3}, f.time)
	otherKey := secondDevice(t, f, "customer-role")
	app := &svc.Server{Identity: f.identity, Config: svc.ServerConfig{LoginInFlight: 2,
		LoginIngress: svc.NewAdmission(svc.AdmissionConfig{PerSource: 400, Shared: 1000}, f.time)}}
	h := app.FixtureHandler()
	const hot = "198.51.100.30"
	const other = "198.51.100.31"
	started, release := make(chan struct{}), make(chan struct{})
	f.provider.check = func(ctx context.Context, id string) error {
		if id != "discord-user-1" {
			return nil
		}
		close(started)
		select {
		case <-release:
			return nil
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	start := time.Now()
	makeBody := func(key ed25519.PrivateKey, code, source string) string {
		return httpLoginBody(t, httpChallenge(t, h, source), key, code, false)
	}
	login := func(body, source string) *httptest.ResponseRecorder {
		return request(t.Context(), h, "POST", "/v2/sessions/discord", body, "", source)
	}
	firstBody := makeBody(f.private, "valid-code", hot)
	otherBody := makeBody(otherKey, "other-code", other)
	hotDone := make(chan int, 1)
	go func() { hotDone <- login(firstBody, hot).Code }()
	receive(t, started)
	// Incoming hot requests are valid fresh proofs which must hit the alias
	// bucket while its first admitted request still holds a provider slot.
	for i := 0; i < 64; i++ {
		expectStatus(t, login(makeBody(f.private, "valid-code", hot), hot), 429)
	}
	close(release)
	if receive(t, hotDone) != 201 {
		t.Fatal("first bounded provider operation did not complete")
	}
	otherStarted, otherRelease := make(chan struct{}), make(chan struct{})
	f.provider.mu.Lock()
	f.provider.check = func(ctx context.Context, id string) error {
		if id != "discord-user-2" {
			return nil
		}
		close(otherStarted)
		select {
		case <-otherRelease:
			return nil
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	f.provider.mu.Unlock()
	otherDone := make(chan int, 1)
	go func() { otherDone <- login(otherBody, other).Code }()
	receive(t, otherStarted)
	for i := 0; i < 64; i++ {
		expectStatus(t, login(makeBody(f.private, "valid-code", hot), hot), 429)
	}
	slowBody := &stalledReader{entered: make(chan struct{}), closed: make(chan struct{})}
	defer slowBody.Close()
	bodyDone := make(chan int, 1)
	go func() {
		r := httptest.NewRequest("POST", "/v2/sessions/discord", slowBody).WithContext(t.Context())
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		h.ServeHTTP(w, r)
		bodyDone <- w.Code
	}()
	receive(t, slowBody.entered)
	overloadCtx, cancelOverload := context.WithTimeout(t.Context(), 50*time.Millisecond)
	defer cancelOverload()
	overloaded := request(overloadCtx, h, "POST", "/v2/device/challenges", "", "", hot)
	expectStatus(t, overloaded, 503)
	if overloaded.Header().Get("Retry-After") == "" {
		t.Fatal("capacity overload lacked Retry-After")
	}
	expectStatus(t, request(t.Context(), app.InternalHandler(), "GET", "/readyz", "", "", other), 200)
	_ = slowBody.Close()
	if receive(t, bodyDone) != 400 {
		t.Fatal("interrupted JSON body did not release its slot")
	}
	close(otherRelease)
	if receive(t, otherDone) != 201 {
		t.Fatal("unrelated Discord account could not log in")
	}
	expectStatus(t, request(t.Context(), h, "POST", "/v2/device/challenges", "", "", other), 201)
	t.Logf("one-CPU fixture case: 128 alias denials, two successful logins, one 503 and readiness/recovery in %s", time.Since(start))
}

type stalledReader struct {
	entered chan struct{}
	closed  chan struct{}
	closes  atomic.Int32
}

func (r *stalledReader) Read([]byte) (int, error) {
	close(r.entered)
	<-r.closed
	return 0, io.ErrClosedPipe
}

func (r *stalledReader) Close() error {
	if r.closes.Add(1) == 1 {
		close(r.closed)
	}
	return nil
}

type stalledWriter struct {
	*httptest.ResponseRecorder
	entered  chan struct{}
	ctx      context.Context
	deadline time.Time
}

func (w *stalledWriter) SetWriteDeadline(d time.Time) error {
	w.deadline = d
	return nil
}

func (w *stalledWriter) Write(p []byte) (int, error) {
	close(w.entered)
	<-w.ctx.Done()
	return 0, w.ctx.Err()
}

func TestSlowProviderOpenReadAndConsumerReleaseDeliverySlot(t *testing.T) {
	for _, stage := range []string{"provider", "open", "read", "consumer"} {
		t.Run(stage, func(t *testing.T) {
			f := setup(t)
			live := f.login(t, false)
			inv := &inventory{channel: svc.Beta}
			inv.makeBlob("verified artifact")
			dir := t.TempDir()
			app := &svc.Server{Identity: f.identity, Inventory: inv, Config: svc.ServerConfig{DeliveryInFlight: 1, RequestTimeout: 200 * time.Millisecond, SpoolDirectory: dir}}
			h := publicV1Handler(app)
			target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
			started := make(chan struct{})
			wait := func(ctx context.Context) error {
				close(started)
				<-ctx.Done()
				return ctx.Err()
			}
			reader := &stalledReader{entered: started, closed: make(chan struct{})}
			open := inv.blob.Open
			switch stage {
			case "provider":
				f.provider.check = func(ctx context.Context, _ string) error { return wait(ctx) }
			case "open":
				inv.blob.Open = func(ctx context.Context) (io.ReadCloser, error) { return nil, wait(ctx) }
			case "read":
				inv.blob.Open = func(context.Context) (io.ReadCloser, error) { return reader, nil }
			}
			ctx, cancel := context.WithCancel(t.Context())
			defer cancel()
			r := httptest.NewRequest("GET", target, nil).WithContext(ctx)
			r.Header.Set("Authorization", "Bearer "+live.AccessToken)
			w := httptest.NewRecorder()
			var response http.ResponseWriter = w
			slow := &stalledWriter{ResponseRecorder: w, entered: started, ctx: ctx}
			if stage == "consumer" {
				response = slow
			}
			var recovered any
			done := make(chan struct{})
			go func() {
				defer close(done)
				defer func() {
					// A stalled consumer after headers aborts the stream; only
					// the consumer stage is expected to hit ErrAbortHandler.
					recovered = recover()
					if recovered != nil && recovered != http.ErrAbortHandler {
						panic(recovered)
					}
				}()
				h.ServeHTTP(response, r)
			}()
			receive(t, started)
			overloadCtx, stopOverload := context.WithTimeout(t.Context(), 50*time.Millisecond)
			expectStatus(t, request(overloadCtx, h, "GET", target, "", live.AccessToken, "198.51.100.33"), 503)
			stopOverload()
			cancel()
			receive(t, done)
			if stage == "consumer" {
				if w.Code != 200 || slow.deadline.IsZero() || w.Body.Len() != 0 {
					t.Fatal("consumer did not abort an already-authorized response with a write deadline")
				}
				if recovered != http.ErrAbortHandler {
					t.Fatalf("consumer abort did not surface ErrAbortHandler: %v", recovered)
				}
			} else if w.Code == 200 || strings.Contains(w.Body.String(), "verified artifact") {
				t.Fatal("interrupted provider work returned protected bytes")
			}
			if stage == "read" && reader.closes.Load() != 1 {
				t.Fatal("stalled reader was not closed exactly once")
			}
			entries, err := os.ReadDir(dir)
			if err != nil || len(entries) != 0 {
				t.Fatal("spool remained after interruption")
			}
			f.provider.check = nil
			inv.blob.Open = open
			expectStatus(t, request(t.Context(), h, "GET", target, "", live.AccessToken, "198.51.100.33"), 200)
		})
	}
}

func TestLoopbackDisconnectClosesReaderAndReleasesSpool(t *testing.T) {
	f := setup(t)
	live := f.login(t, false)
	reader := &stalledReader{entered: make(chan struct{}), closed: make(chan struct{})}
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("verified fixture")
	open := inv.blob.Open
	inv.blob.Open = func(context.Context) (io.ReadCloser, error) { return reader, nil }
	events := make(chan svc.RequestEvent, 2)
	dir := t.TempDir()
	app := &svc.Server{Identity: f.identity, Inventory: inv, Config: svc.ServerConfig{DeliveryInFlight: 1, SpoolDirectory: dir, Telemetry: events}}
	ts := httptest.NewServer(publicV1Handler(app))
	defer ts.Close()
	path := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	conn, err := net.DialTimeout("tcp", ts.Listener.Addr().String(), testBound)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(testBound))
	if _, err := fmt.Fprintf(conn, "GET %s HTTP/1.1\r\nHost: fixture\r\nAuthorization: Bearer %s\r\n\r\n", path, live.AccessToken); err != nil {
		t.Fatal(err)
	}
	receive(t, reader.entered)
	_ = conn.Close()
	receive(t, reader.closed)
	if event := receive(t, events); event.Status != 503 || event.Route != "release_target" {
		t.Fatal("disconnect did not end the handler before success")
	}
	if entries, err := os.ReadDir(dir); err != nil || len(entries) != 0 || reader.closes.Load() != 1 {
		t.Fatal("disconnect did not retire the reader and spool")
	}
	inv.blob.Open = open
	expectStatus(t, request(t.Context(), publicV1Handler(app), "GET", path, "", live.AccessToken, "198.51.100.35"), 200)
}

type zeroProgressReader struct{}

func (zeroProgressReader) Read([]byte) (int, error) { return 0, nil }

func TestBlobSizeAndProgressFailuresReturnNoProtectedBytes(t *testing.T) {
	for _, mode := range []string{"empty", "oversize", "truncated", "extra", "no-progress"} {
		t.Run(mode, func(t *testing.T) {
			f := setup(t)
			live := f.login(t, false)
			inv := &inventory{channel: svc.Beta}
			const payload = "protected payload"
			inv.makeBlob(payload)
			switch mode {
			case "empty":
				inv.blob.Size = 0
			case "oversize":
				inv.blob.Size = (128 << 20) + 1
			case "truncated":
				inv.blob.Size++
			case "extra":
				inv.blob.Size--
			case "no-progress":
				inv.blob.Open = func(context.Context) (io.ReadCloser, error) {
					return io.NopCloser(zeroProgressReader{}), nil
				}
			}
			dir := t.TempDir()
			handler := publicV1Handler(&svc.Server{Identity: f.identity, Inventory: inv, Config: svc.ServerConfig{SpoolDirectory: dir}})
			path := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
			w := request(t.Context(), handler, "GET", path, "", live.AccessToken, "198.51.100.36")
			expectStatus(t, w, 503)
			if strings.Contains(w.Body.String(), payload) || w.Header().Get("Content-Type") != "application/json; charset=utf-8" {
				t.Fatal("invalid object response contained file bytes")
			}
			if entries, err := os.ReadDir(dir); err != nil || len(entries) != 0 {
				t.Fatal("failed spool left a temporary file")
			}
		})
	}
}

func TestAppParserBoundaryAndRecoveryMatrix(t *testing.T) {
	f := setup(t)
	app := &svc.Server{Identity: f.identity, Config: svc.ServerConfig{LoginIngress: svc.NewAdmission(svc.AdmissionConfig{PerSource: 100, Shared: 1000}, nil)}}
	h := app.FixtureHandler()
	c := httpChallenge(t, h, "198.51.100.40")
	valid := httpLoginBody(t, c, f.private, "valid-code", false)
	const path = "/v2/sessions/discord"
	for _, item := range []struct {
		name, body string
		want       int
	}{
		{"duplicate", strings.Replace(valid, "{", `{"authorizationCode":"wrong",`, 1), 400},
		{"case variant", strings.Replace(valid, "{", `{"AuthorizationCode":"wrong",`, 1), 400},
		{"case variant only", strings.Replace(valid, "authorizationCode", "AuthorizationCode", 1), 400},
		{"escaped duplicate", strings.Replace(valid, "{", `{"\u0061uthorizationCode":"wrong",`, 1), 400},
		{"trailing", valid + "{}", 400},
		{"null", "null", 400},
		{"null scalar", strings.Replace(valid, "false", "null", 1), 400},
		{"bom", "\ufeff" + valid, 400},
		{"invalid utf8", strings.Replace(valid, "bound-signal", "\xff", 1), 400},
		{"deep", strings.Repeat("[", 14) + "0" + strings.Repeat("]", 14), 400},
		{"oversize", valid + strings.Repeat(" ", 16*1024), 413},
	} {
		t.Run(item.name, func(t *testing.T) {
			expectStatus(t, request(t.Context(), h, "POST", path, item.body, "", "198.51.100.40"), item.want)
		})
	}
	expectStatus(t, request(t.Context(), h, "POST", path, valid, "", "198.51.100.40"), 201)
	live := f.login(t, false)
	for _, item := range []struct {
		name, path string
		headers    func(*http.Request)
		want       int
	}{
		{"host counts as one", "/v1/me", func(r *http.Request) {
			for i := 0; i < 63; i++ {
				r.Header.Set(fmt.Sprintf("X-F-%d", i), "a")
			}
		}, 431},
		{"field boundary", "/v1/me", func(r *http.Request) {
			for i := 0; i < 62; i++ {
				r.Header.Set(fmt.Sprintf("X-F-%d", i), "a")
			}
		}, 200},
		{"host bytes", "/v1/me", func(r *http.Request) { r.Host = strings.Repeat("h", 16*1024) }, 431},
		{"header bytes", "/v1/me", func(r *http.Request) { r.Header.Set("X-Large", strings.Repeat("x", 16*1024)) }, 431},
		{"line", "/v1/" + strings.Repeat("x", 256), func(*http.Request) {}, 431},
		{"duplicate authorization", "/v1/me", func(r *http.Request) { r.Header.Add("Authorization", "Bearer "+live.AccessToken) }, 400},
		{"combined authorization", "/v1/me", func(r *http.Request) { r.Header.Set("Authorization", "Bearer a, Bearer b") }, 400},
		{"empty query", "/v1/me?", func(*http.Request) {}, 400},
		{"encoded separator", "/v1%2fme", func(*http.Request) {}, 400},
		{"range", "/v1/me", func(r *http.Request) { r.Header.Set("Range", "") }, 400},
		{"transfer encoding", "/v1/me", func(r *http.Request) { r.TransferEncoding = []string{"chunked"} }, 400},
	} {
		t.Run(item.name, func(t *testing.T) {
			r := httptest.NewRequest("GET", item.path, nil)
			r.Header.Set("Authorization", "Bearer "+live.AccessToken)
			item.headers(r)
			w := httptest.NewRecorder()
			h.ServeHTTP(w, r)
			expectStatus(t, w, item.want)
		})
	}
	expectStatus(t, request(t.Context(), h, "GET", "/v1/me", "", live.AccessToken, "198.51.100.40"), 200)
}

func TestLoopbackSlowHeadersAndBodyRecover(t *testing.T) {
	f := setup(t)
	app := &svc.Server{Identity: f.identity, Config: svc.ServerConfig{RequestTimeout: 100 * time.Millisecond, LoginInFlight: 1}}
	ts := httptest.NewUnstartedServer(app.FixtureHandler())
	ts.Config.ReadHeaderTimeout = 100 * time.Millisecond
	ts.Start()
	defer ts.Close()
	for _, test := range []struct{ name, data string }{
		{"slow header", "GET /v1/me HTTP/1.1\r\nHost: fixture\r\nX-Incomplete:"},
		{"slow body", "POST /v2/sessions/discord HTTP/1.1\r\nHost: fixture\r\nContent-Type: application/json\r\nContent-Length: 256\r\nConnection: close\r\n\r\n{"},
	} {
		t.Run(test.name, func(t *testing.T) {
			conn, err := net.DialTimeout("tcp", ts.Listener.Addr().String(), testBound)
			if err != nil {
				t.Fatal(err)
			}
			defer conn.Close()
			_ = conn.SetDeadline(time.Now().Add(testBound))
			if _, err = io.WriteString(conn, test.data); err != nil {
				t.Fatal(err)
			}
			response, err := http.ReadResponse(bufio.NewReader(conn), nil)
			if response != nil {
				response.Body.Close()
				if response.StatusCode >= 200 && response.StatusCode < 300 {
					t.Fatal("partial request was accepted")
				}
			}
			if ne, ok := err.(net.Error); ok && ne.Timeout() {
				t.Fatal("server did not recover before client test deadline")
			}
		})
	}
	client := ts.Client()
	client.Timeout = testBound
	response, err := client.Post(ts.URL+"/v2/device/challenges", "application/json", nil)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	if response.StatusCode != 201 {
		t.Fatalf("listener recovery status=%d", response.StatusCode)
	}
}

func TestParsedHTTP1AndHTTP2HeaderBoundaries(t *testing.T) {
	f := setup(t)
	live := f.login(t, false)
	const path = "/v1/me"
	app := &svc.Server{Identity: f.identity}
	ts := httptest.NewUnstartedServer(publicV1Handler(app))
	ts.EnableHTTP2 = true
	ts.StartTLS()
	defer ts.Close()
	client := ts.Client()
	client.Timeout = testBound
	client.Transport.(*http.Transport).DisableCompression = true
	for _, tc := range []struct {
		name          string
		extra, status int
	}{
		{"exactly 64 fields", 62, 200},
		{"65 fields including authority", 63, 431},
		{"recovery", 0, 200},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r, err := http.NewRequestWithContext(t.Context(), "GET", ts.URL+path, nil)
			if err != nil {
				t.Fatal(err)
			}
			r.Header["User-Agent"] = nil
			r.Header.Set("Authorization", "Bearer "+live.AccessToken)
			for i := 0; i < tc.extra; i++ {
				r.Header.Set(fmt.Sprintf("X-K-%d", i), "x")
			}
			response, err := client.Do(r)
			if err != nil {
				t.Fatal(err)
			}
			_ = response.Body.Close()
			if response.ProtoMajor != 2 || response.StatusCode != tc.status {
				t.Fatalf("HTTP/2 parsed limit status=%d proto=%s", response.StatusCode, response.Proto)
			}
		})
	}

	http1 := httptest.NewUnstartedServer(publicV1Handler(app))
	http1.Config.MaxHeaderBytes = 16 * 1024
	http1.Start()
	defer http1.Close()
	rawStatus := func(text string) int {
		t.Helper()
		conn, err := net.DialTimeout("tcp", http1.Listener.Addr().String(), testBound)
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		_ = conn.SetDeadline(time.Now().Add(testBound))
		if _, err = io.WriteString(conn, text); err != nil {
			t.Fatal(err)
		}
		response, err := http.ReadResponse(bufio.NewReader(conn), nil)
		if err != nil {
			t.Fatal(err)
		}
		_ = response.Body.Close()
		return response.StatusCode
	}
	headers := "Host: fixture\r\nAuthorization: Bearer " + live.AccessToken + "\r\nConnection: close\r\n"
	line := "GET " + path + " HTTP/1.1\r\n"
	exactHeader := strings.Repeat("x", 16384-len(line+headers+"X-Pad: \r\n\r\n"))
	for _, tc := range []struct {
		text   string
		status int
	}{
		{line + headers + "Host: duplicate\r\n\r\n", 400},
		{line + headers + "X-Pad: " + exactHeader + "\r\n\r\n", 200},
		{line + headers + "X-Pad: " + exactHeader + "x\r\n\r\n", 431},
		{"GET /" + strings.Repeat("a", 240) + " HTTP/1.1\r\n" + headers + "\r\n", 404},
		{"GET /" + strings.Repeat("a", 241) + " HTTP/1.1\r\n" + headers + "\r\n", 431},
		{line + headers + "\r\n", 200},
	} {
		if got := rawStatus(tc.text); got != tc.status {
			t.Fatalf("HTTP/1.1 wire status=%d, want %d", got, tc.status)
		}
	}
}
