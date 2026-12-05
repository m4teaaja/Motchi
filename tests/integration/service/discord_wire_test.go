package service_test

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strconv"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

type browserExchange struct {
	Name, Method, Path, Target, Body, Request, Error        string
	AccountID, AccountUsername, ClaimToken, ProviderOutcome string
	Status                                                  int
	Headers                                                 map[string]string
}

func TestDiscordBrowserWireGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]browserExchange](t, "exchanges")
	byName := map[string]browserExchange{}
	for _, v := range vectors {
		byName[v.Name] = v
	}
	// Consumer-side negative wire vectors describe prohibited response variants.
	// Feed the same setup to the provider and assert the corresponding valid wire.
	positive := map[string]string{
		"discord-off-forbids-refresh": "discord-off", "discord-on-requires-refresh": "discord-on",
		"auth-401-no-bearer-challenge": "proof-rejected", "auth-401-must-not-be-302": "proof-rejected", "v2-poll-rejects-v1-error": "proof-rejected",
		"discord-poll-pending-wrong-delay": "discord-poll-pending", "discord-poll-pending-with-body": "discord-poll-pending", "discord-poll-pending-with-location": "discord-poll-pending",
		"callback-confirm-csp-excludes-discord": "callback-query-free-html", "callback-leaking-location": "callback-303", "callback-cross-origin-location": "callback-303",
		"callback-missing-no-referrer": "callback-303", "callback-without-query-must-not-redirect": "callback-query-free-html", "callback-refuses-dynamic-html": "callback-query-free-html",
		"callback-leaking-query-in-diagnostic": "callback-303", "callback-leaking-decoded-code-in-diagnostic": "callback-303", "callback-malformed-query-redaction": "callback-malformed-query-safe-error",
		"allow-disallows-implicit-head": "allow-callback-get", "browser-start-refuses-no-referrer": "browser-start-static", "browser-start-csp-requires-discord": "browser-start-static",
		"browser-start-redirect-refuses-plain": "browser-start-bound-redirect", "browser-start-redirect-refuses-unscoped-cookie": "browser-start-bound-redirect",
		"browser-confirm-must-clear-cookie": "browser-confirm-clears-cookie", "local-code-must-preserve-browser-binding": "local-code-confirms-without-clearing-binding",
		"callback-refuses-unescaped-provider-identity": "callback-shows-provider-verified-identity", "browser-stale-claim-token-refuses-cookie-clear": "browser-stale-claim-token-keeps-cookie",
	}
	count := 0
	for _, v := range vectors {
		if v.Path != qaChallenge && v.Path != qaPoll && v.Path != qaStart && v.Path != qaCallback && v.Path != qaConfirm {
			continue
		}
		count++
		t.Run(v.Name, func(t *testing.T) {
			expected := v
			if v.Error != "" {
				var ok bool
				expected, ok = byName[positive[v.Name]]
				if !ok {
					t.Fatal("negative wire vector lacks replay setup")
				}
				if v.Name == "allow-disallows-implicit-head" {
					expected.Method = v.Method
				}
			}
			capture := new(bytes.Buffer)
			previous := log.Writer()
			log.SetOutput(capture)
			t.Cleanup(func() { log.SetOutput(previous) })
			h := newBrowserTest(t, false)
			w, token := replayBrowserExchange(h, expected)
			h.check(w, expected.Status)
			for name, value := range expected.Headers {
				if name == "X-Request-ID" || name == "Set-Cookie" && expected.Name == "browser-start-bound-redirect" || name == "Location" && expected.Name == "browser-start-bound-redirect" {
					continue
				}
				actual := w.Header().Get(name)
				if name == "Content-Type" && value == "application/json" {
					actual, _, _ = strings.Cut(actual, ";")
				}
				if actual != value {
					t.Errorf("%s differs from wire golden", name)
				}
			}
			if expected.Status == 200 && expected.Body != "" {
				body := expected.Body
				if token != "" {
					body = strings.ReplaceAll(body, expected.ClaimToken, token)
				}
				if w.Body.String() != body {
					t.Error("HTML body differs from golden")
				}
			}
			if expected.Status >= 400 {
				var body map[string]string
				if json.Unmarshal(w.Body.Bytes(), &body) != nil || len(body) != 2 || body["requestId"] != w.Header().Get("X-Request-ID") {
					t.Fatal("error body is not closed")
				}
				var expectedBody map[string]string
				if json.Unmarshal([]byte(expected.Body), &expectedBody) != nil || body["error"] != expectedBody["error"] {
					t.Fatal("error code differs from golden")
				}
			}
			logged := capture.String()
			for _, secret := range []string{qaSecret, qaOAuthToken, "credential-redirect-A3", "fixture%2Boauth", "fixture+oauth", "code=%ZZ"} {
				if strings.Contains(logged, secret) {
					t.Fatal("diagnostic contains a provider or callback credential")
				}
			}
		})
	}
	if count != 64 {
		t.Fatalf("replayed %d A3 HTTP wire goldens", count)
	}
}

func replayBrowserExchange(h *browserTest, v browserExchange) (*httptest.ResponseRecorder, string) {
	h.t.Helper()
	if v.ProviderOutcome != "" {
		c := h.available()
		h.tokenOutcome = v.ProviderOutcome
		w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
		h.phase(c, "spent")
		if h.tokenCalls.Load() != 1 || h.memberCalls.Load() != 0 || h.redirectHits.Load() != 0 {
			h.t.Fatal("failed redemption retried, followed a redirect, or reached membership")
		}
		h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 401)
		return w, ""
	}
	target := v.Target
	if target == "" {
		target = v.Path
	}
	switch v.Name {
	case "challenge":
		return h.request(v.Method, target, v.Request, ""), ""
	case "discord-off", "discord-on", "discord-default-off":
		on := v.Name == "discord-on"
		var remember *bool
		if v.Name != "discord-default-off" {
			remember = &on
		}
		c := h.approved(remember)
		w := h.request(v.Method, target, jsonText(h.proof(c, remember, false)), "")
		h.check(w, 201)
		h.issued(w, c, qaAccount, on)
		return w, ""
	case "discord-poll-pending", "proof-rejected":
		c := h.create(qaStartCode, qaConfirmCode)
		return h.request(v.Method, target, jsonText(h.proof(c, nil, v.Name == "proof-rejected")), ""), ""
	case "status-404":
		return h.request(v.Method, target+"/unknown", "", ""), ""
	case "status-413":
		return h.request(v.Method, target, strings.Repeat("x", 16*1024+1), ""), ""
	case "status-415":
		return h.request(v.Method, target, "", "", func(r *http.Request) { r.Header.Set("Content-Type", "text/plain") }), ""
	case "status-431":
		return h.request(v.Method, target, "", "", func(r *http.Request) { r.Header.Set("X-QA", strings.Repeat("x", 16*1024)) }), ""
	case "status-429":
		h.server.Config.LoginIngress = svc.NewAdmission(svc.AdmissionConfig{Window: time.Second, PerSource: 1}, &clock{now: qaUTC})
		same := func(r *http.Request) { r.RemoteAddr = "192.0.2.99:12345" }
		h.check(h.request(v.Method, target, "{}", "", same), 400)
		return h.request(v.Method, target, "{}", "", same), ""
	case "status-500", "status-503":
		c := h.create(qaStartCode, qaConfirmCode)
		h.repo.browserFault = svc.ErrUnavailable
		if v.Status == 500 {
			h.repo.browserFault = &svc.APIError{Status: 500, Code: "internal_error"}
		}
		return h.request(v.Method, target, jsonText(h.proof(c, nil, false)), ""), ""
	case "browser-start-bound-redirect":
		c := h.create(qaStartCode, qaConfirmCode)
		return h.bind(c, qaStartCode, 303), ""
	case "local-code-confirms-without-clearing-binding":
		c := h.create(qaStartCode, qaConfirmCode)
		h.bind(c, c.start, 303)
		h.callback(c, "first", c.cookie)
		w := h.request(v.Method, target, v.Request, c.cookie)
		if w.Header().Get("Set-Cookie") != "" {
			h.t.Fatal("local confirmation changed cookie binding")
		}
		return w, ""
	case "callback-shows-provider-verified-identity", "browser-confirm-clears-cookie", "browser-reject-clears-cookie", "browser-stale-claim-token-keeps-cookie":
		account := v.AccountID
		if account == "" {
			account = "987654321098765432"
		}
		h.username = v.AccountUsername
		if h.username == "" {
			h.username = qaUsername
		}
		h.discord.identify = func(context.Context, string) (svc.DiscordIdentity, error) {
			return svc.DiscordIdentity{UserID: account, Username: h.username}, nil
		}
		c := h.available()
		h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 202)
		token := h.view(c.cookie, account)
		if v.Method == "GET" {
			return h.request(v.Method, target, "", c.cookie), token
		}
		body := v.Request
		if v.Status == 204 {
			_, action, _ := strings.Cut(body, "&")
			body = "claimToken=" + token + "&" + action
		}
		w := h.request(v.Method, target, body, c.cookie)
		if v.Status == 401 && w.Header().Get("Set-Cookie") != "" {
			h.t.Fatal("stale claim cleared current cookie")
		}
		return w, ""
	}
	return h.request(v.Method, target, v.Request, ""), ""
}

type browserIngressVector struct {
	Name, Method, Target, FormBody, ContentType, Origin, BrowserCookie, Expected string
	Version, BodyBytes, HeaderBytes, AuthFields, OriginFields, CookieFields      int
}

func TestDiscordBrowserIngressGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]browserIngressVector](t, "ingress")
	count := 0
	for _, v := range vectors {
		if !strings.HasPrefix(v.Name, "callback-") && !strings.HasPrefix(v.Name, "start-") && !strings.HasPrefix(v.Name, "confirm-") {
			continue
		}
		count++
		t.Run(v.Name, func(t *testing.T) {
			h := newBrowserTest(t, false)
			method := v.Method
			if method == "" {
				method = "POST"
			}
			body, cookie := v.FormBody, ""
			if v.BrowserCookie != "" {
				cookie = "__Host-motchi-discord=" + v.BrowserCookie
			}
			if v.BodyBytes > len(body) {
				body += strings.Repeat("x", v.BodyBytes-len(body))
			}
			want, _ := strconv.Atoi(v.Expected)
			if v.Expected == "admitted" {
				switch {
				case v.Target == qaCallback:
					want = 200
				case method == "GET":
					want = 303
				case v.Target == qaStart:
					h.create(qaStartCode, qaConfirmCode)
					want = 303
				case v.Target == qaConfirm:
					c := h.create(qaStartCode, qaConfirmCode)
					h.bind(c, c.start, 303)
					h.callback(c, "first", c.cookie)
					cookie = c.cookie
					want = 200
				default:
					t.Fatal("missing admitted ingress setup")
				}
			}
			w := h.request(method, v.Target, body, cookie, func(r *http.Request) {
				if method == "POST" {
					r.Header.Del("Origin")
					for range v.OriginFields {
						r.Header.Add("Origin", v.Origin)
					}
					if v.ContentType != "" {
						r.Header.Set("Content-Type", v.ContentType)
					}
				}
				if v.Version == 2 {
					r.Proto = "HTTP/2.0"
					r.ProtoMajor = 2
					r.ProtoMinor = 0
				}
				for range v.AuthFields {
					r.Header.Add("Authorization", "Bearer qa")
				}
				if v.CookieFields > 1 {
					r.Header.Add("Cookie", cookie)
				}
				if v.HeaderBytes > 16*1024 {
					r.Header.Set("X-Padding", strings.Repeat("x", v.HeaderBytes-len(r.Method)-len(r.RequestURI)-len(r.Host)-len("  HTTP/1.1\r\nHost: \r\nX-Padding: \r\n\r\n")))
				}
			})
			h.check(w, want)
			if want == 303 && method == "GET" && w.Header().Get("Location") != qaCallback {
				t.Fatal("callback retained query or accepted open redirect")
			}
		})
	}
	if count != 47 {
		t.Fatalf("replayed %d browser ingress goldens", count)
	}
}

func TestDiscordCallbackBindingsAndLogRedaction(t *testing.T) {
	var captured bytes.Buffer
	previous := log.Writer()
	log.SetOutput(&captured)
	t.Cleanup(func() { log.SetOutput(previous) })
	h := newBrowserTest(t, false)
	first := h.create(qaStartCode, qaConfirmCode)
	second := h.create("23456789ABCD", "DEFGHJKMNPQR")
	h.bind(first, first.start, 303)
	h.bind(second, second.start, 303)
	for _, attempt := range []struct {
		claim  *testClaim
		cookie string
	}{{first, second.cookie}, {second, first.cookie}, {first, ""}} {
		h.callback(attempt.claim, "encoded+/secret-callback-A3", attempt.cookie)
		h.phase(attempt.claim, "pending")
	}
	for _, target := range []string{
		callbackTarget(first.State, "secret-callback-A3", "") + "&next=https://attacker.example/",
		callbackTarget(first.State, "secret-callback-A3", "") + "&%63ode=duplicate",
		qaCallback + "?code=%ZZsecret-callback-A3&state=" + first.State + "&iss=https://discord.com",
	} {
		h.check(h.request("GET", target, "", first.cookie), 400)
	}
	h.callback(first, "once%2Fopaque", first.cookie)
	h.callback(first, "secret-callback-A3", first.cookie)
	h.phase(first, "staged")
	h.check(h.request("POST", qaConfirm, "code="+first.confirm, first.cookie), 200)
	h.tokenOutcome = "dns_failure"
	w := h.request("POST", qaPoll, jsonText(h.proof(first, nil, false)), "")
	h.check(w, 503)
	if h.tokenCalls.Load() != 1 || h.redirectHits.Load() != 0 {
		t.Fatal("provider repeated or followed redirect")
	}
	for len(h.events) > 0 {
		e := <-h.events
		_, _ = fmt.Fprintln(&captured, e.Route, e.RequestID, e.Status)
		if strings.Contains(e.Route, "?") {
			t.Fatal("telemetry route unexpectedly contains query")
		}
	}
	for _, secret := range []string{"secret-callback-A3", "once%2Fopaque", first.State, second.State, first.cookie, second.cookie, qaSecret, qaOAuthToken, qaStartCode, qaConfirmCode} {
		if strings.Contains(captured.String(), secret) {
			t.Fatal("browser or provider credential appeared in logs")
		}
	}
}

func TestDiscordIssuanceAuditRollbackAndSubmissionBinding(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.approved(nil)
	for _, change := range []struct {
		field string
		value any
	}{{"hwidSignal", "changed-hwid"}, {"remember", true}, {"pkceVerifier", strings.Repeat("b", 43)}} {
		body := h.proof(c, nil, false)
		body[change.field] = change.value
		h.check(h.request("POST", qaPoll, jsonText(body), ""), 401)
		h.phase(c, "approved")
	}
	if h.memberCalls.Load() != 0 {
		t.Fatal("changed submission reached membership")
	}
	h.repo.audit.SetUnavailable(true)
	// A failed issuing reservation rolls the phase back to Approved, runs no
	// membership work and returns the generic not_ready response.
	h.requireNotReady(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""))
	h.phase(c, "approved")
	if len(h.repo.v2) != 0 || h.memberCalls.Load() != 0 {
		t.Fatal("audit failure leaked an issuance mutation or ran membership")
	}
	h.repo.setAuditUnavailable(h.t, false)
	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	h.check(w, 201)
	h.issued(w, c, qaAccount, false)
	if h.memberCalls.Load() != 1 {
		t.Fatalf("recovered issuance made %d membership calls, want 1", h.memberCalls.Load())
	}
	// The retry issued once; a replay of the same submission is refused.
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 401)
	if h.memberCalls.Load() != 1 {
		t.Fatal("replay after issuance reached membership again")
	}
}

// TestDiscordFinalIssuanceAuditRefusalCommitsNothing covers the second mandatory
// audit: the issuing reservation and the membership check succeed, then the
// discord.issue audit is refused. The session transaction must publish nothing,
// the 503 must carry no credentials, and a replay must be refused before membership.
func TestDiscordFinalIssuanceAuditRefusalCommitsNothing(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.approved(nil)
	h.repo.refuseAuditAction = "discord.issue"
	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	// requireNotReady also asserts the closed generic body: no token fields and no cookie.
	h.requireNotReady(w)
	if h.memberCalls.Load() != 1 {
		t.Fatalf("refused issuance made %d membership calls, want 1", h.memberCalls.Load())
	}
	if len(h.repo.v2) != 0 {
		t.Fatal("refused issuance published a device or session mutation")
	}
	if rows := h.confirmRows("discord.issue", "allow", "approved"); len(rows) != 0 {
		t.Fatalf("refused discord.issue audit was committed: %+v", rows)
	}
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 401)
	if h.memberCalls.Load() != 1 {
		t.Fatal("replay after refused issuance reached membership again")
	}
	if len(h.repo.v2) != 0 {
		t.Fatal("replay after refused issuance published a session")
	}
}

func TestDiscordRejectsRedirectBeforeSecondRequest(t *testing.T) {
	for _, outcome := range []string{"refused_redirect", "malformed_redirect"} {
		t.Run(outcome, func(t *testing.T) {
			h := newBrowserTest(t, false)
			c := h.available()
			h.tokenOutcome = outcome
			h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 401)
			if h.redirectHits.Load() != 0 || h.tokenCalls.Load() != 1 || h.identityCalls.Load() != 0 {
				t.Fatal("received provider redirect was followed")
			}
		})
	}
}

func TestDiscordCallbackSingleDecode(t *testing.T) {
	h := newBrowserTest(t, true)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, 303)
	want := "first%2Fopaque+value"
	h.callback(c, want, c.cookie)
	// The first callback wins over the later percent-encoded replacement.
	w := h.request("GET", qaCallback+"?code="+url.QueryEscape("replacement%2Fvalue")+"&state="+c.State+"&iss=https://discord.com", "", c.cookie)
	h.check(w, 303)
	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), 200)
	done := make(chan *httptest.ResponseRecorder, 1)
	go func() { done <- h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "") }()
	call := receiveBrowser(t, h.token)
	if call.value != want {
		t.Fatal("replayed callback replaced the first code")
	}
	call.answer <- providerAnswer{outcome: "denied"}
	h.check(receiveBrowser(t, done), 401)
}

func TestDiscordClaimCannotIssueTwice(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.approved(nil)
	body := jsonText(h.proof(c, nil, false))
	h.check(h.request("POST", qaPoll, body, ""), 201)
	h.check(h.request("POST", qaPoll, body, ""), 401)
	if h.tokenCalls.Load() != 1 || h.memberCalls.Load() != 1 || len(h.repo.v2) != 1 {
		t.Fatal("single-use claim repeated exchange, membership or session issuance")
	}
}

func TestDiscordLaneRefusalCleanupCallPath(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.approved(nil)
	tokenCalls, identityCalls, memberCalls := h.tokenCalls.Load(), h.identityCalls.Load(), h.memberCalls.Load()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	// This hook runs after the transaction visitor and is installed only for
	// the final poll of an already approved claim.
	h.repo.updateDiscordAfterHook = cancel
	request, w := h.req(http.MethodPost, qaPoll, jsonText(h.proof(c, nil, false)), "", nil)
	request = request.WithContext(ctx)
	h.server.QAHandler().ServeHTTP(w, request)
	h.check(w, http.StatusServiceUnavailable)
	h.phase(c, "spent")
	if h.tokenCalls.Load() != tokenCalls || h.identityCalls.Load() != identityCalls || h.memberCalls.Load() != memberCalls || len(h.repo.v2) != 0 {
		t.Fatal("issuance ran after the account-scoped auth permit was refused")
	}
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	events := h.repo.browserLog
	if len(events) == 0 {
		t.Fatal("lane refusal did not record cleanup")
	}
	event := events[len(events)-1]
	if event.Action != "discord.cleanup" || event.Outcome != "deny" || event.Reason != "lane_refused" || event.RequestID != w.Header().Get("X-Request-ID") {
		t.Fatalf("lane refusal cleanup event = %+v", event)
	}
}

func TestDiscordRequestTerminationCleanupCallPath(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.available()
	// This QA-only guard models the durable adapter's changed-claim audit
	// requirement so the GET path can be exercised without PostgreSQL.
	h.repo.requireDiscordAudit = true
	utc, mono := 121, 121
	h.clock.set(&utc, &mono)
	w := h.request(http.MethodGet, qaCallback, "", c.cookie)
	h.check(w, http.StatusServiceUnavailable)
	h.phase(c, "spent")
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	if len(h.repo.browserLog) == 0 {
		t.Fatal("request termination did not record cleanup")
	}
	event := h.repo.browserLog[len(h.repo.browserLog)-1]
	if event.Action != "discord.cleanup" || event.Outcome != "deny" || event.Reason != "request_termination" || event.RequestID != w.Header().Get("X-Request-ID") {
		t.Fatalf("request termination cleanup event = %+v", event)
	}
}

func TestDiscordBrowserAndAuthAdmissionAreIndependent(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	sameSource := func(r *http.Request) {
		r.RemoteAddr = "192.0.2.111:1234"
		r.Header.Set("X-Forwarded-For", fmt.Sprintf("198.51.100.%d", h.source.Load()))
	}
	for range 12 {
		h.check(h.request("GET", qaStart, "", "", sameSource), 200)
	}
	w := h.request("GET", qaStart, "", "", sameSource)
	h.check(w, 429)
	if retry, err := strconv.Atoi(w.Header().Get("Retry-After")); err != nil || retry < 1 || retry > 60 {
		t.Fatal("browser rejection did not return the bounded window remainder")
	}
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "", sameSource), 202)
}

func TestDiscordEntitlementDenialAuditsBeforeReply(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.approved(nil)
	h.discord.members[qaAccount] = false
	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	h.check(w, 403)
	h.phase(c, "spent")
	if len(h.repo.v2) != 0 || len(h.repo.browserLog) == 0 {
		t.Fatal("entitlement denial produced a mutation or skipped audit")
	}
	event := h.repo.browserLog[len(h.repo.browserLog)-1]
	if event.Outcome != "deny" || event.RequestID != w.Header().Get("X-Request-ID") || event.Actor == qaAccount {
		t.Fatal("denial audit did not correlate the response and opaque actor")
	}
}

func TestDiscordFailedDenialAuditErasesStagedCode(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, 303)
	h.callback(c, "first", c.cookie)
	h.repo.audit.SetUnavailable(true)
	h.check(h.request("POST", qaConfirm, "code="+qaStartCode, c.cookie), 503)
	h.phase(c, "spent")
	h.repo.setAuditUnavailable(h.t, false)
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 401)
	if h.tokenCalls.Load() != 0 {
		t.Fatal("a code survived failed confirmation and audit")
	}
}
