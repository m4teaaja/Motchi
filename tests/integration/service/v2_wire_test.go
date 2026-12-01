package service_test

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestDuplicateStartCommitmentReturnsAuthenticationFailure(t *testing.T) {
	h := newAuthTest(t)
	challenge := map[string]string{"operation": "discord", "devicePublicKey": sha64("device"),
		"pkceChallenge": sha64(qaVerifier), "browserStartCommitment": sha64("MOTCHI-DISCORD-START-V2:" + qaStartCode),
		"browserConfirmCommitment": sha64("MOTCHI-DISCORD-CONFIRM-V2:" + qaConfirmCode)}
	checkV2Wire(t, h.request("POST", qaChallenge, jsonText(challenge), ""), 201, "", 0)
	// A duplicate start commitment is rejected until the earlier transaction
	// expires. The challenge OpenAPI operation omits 401; this pins the current
	// handler behavior behind the steward contract question in S07.md.
	checkV2Wire(t, h.request("POST", qaChallenge, jsonText(challenge), ""), 401, "authentication_failed", 301)
}

func TestV2RemainingWireGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]struct {
		browserExchange
		Startup, ArtifactBytes int
	}](t, "exchanges")
	type vector = struct {
		browserExchange
		Startup, ArtifactBytes int
	}
	byName := make(map[string]vector)
	for _, v := range vectors {
		byName[v.Name] = v
	}
	// The negative vectors pin what a consumer must reject. Under the
	// corresponding setup, assert the actual origin emits valid wire.
	corrected := map[string]string{
		"me-401-missing-challenge":                              "me-missing-bearer",
		"me-401-wrong-challenge":                                "me-missing-bearer",
		"protected-401-no-exchange-code":                        "me-missing-bearer",
		"target-denial-artifact-leak":                           "target-forbidden",
		"request-id-join":                                       "active-bearer-role-withdrawn",
		"missing-no-store":                                      "me",
		"retry-after-low":                                       "target-quota",
		"retry-after-high":                                      "target-snapshot-changed",
		"retry-after-date-forbidden":                            "target-quota",
		"retry-after-unexpected":                                "active-bearer-role-withdrawn",
		"allow-missing":                                         "allow-only-routed-method",
		"allow-wrong":                                           "allow-only-routed-method",
		"target-content-length-mismatch":                        "exact-target-byte-response",
		"target-redirect-refused":                               "exact-target-byte-response",
		"allow-rejects-405-for-supported-method":                "me",
		"v1-fixture-rejects-v2-error":                           "v1-fixture-invalid-credentials",
		"v1-fixture-rejects-bearer-challenge":                   "v1-fixture-invalid-credentials",
		"refresh-gateway-503-is-ambiguous":                      "refresh-origin-unknown-commit",
		"refresh-incomplete-origin-503-is-ambiguous":            "refresh-origin-proven-uncommitted",
		"refresh-transport-failure-after-dispatch-is-ambiguous": "refresh-origin-unknown-commit",
		"refresh-gateway-timeout-is-ambiguous":                  "refresh-origin-unknown-commit",
	}
	for _, v := range vectors {
		if v.Path == qaChallenge || strings.HasPrefix(v.Path, qaPoll) {
			continue
		}
		t.Run(v.Name, func(t *testing.T) {
			want := v
			if v.Error != "" {
				var ok bool
				want, ok = byName[corrected[v.Name]]
				if !ok {
					t.Fatal("no provider setup for wire vector")
				}
			}
			h := newAuthTest(t)
			w := replayV2Wire(h, want.browserExchange)
			var code struct{ Error string }
			if want.Status >= 400 {
				if err := json.Unmarshal([]byte(want.Body), &code); err != nil {
					t.Fatal("invalid error golden")
				}
			}
			checkV2Wire(t, w, want.Status, code.Error, want.Startup)
			for name, value := range want.Headers {
				if name == "X-Request-ID" {
					continue
				}
				actual := w.Header().Values(name)
				if value == "application/json" && len(actual) == 1 {
					actual[0], _, _ = strings.Cut(actual[0], ";")
				}
				if len(actual) != 1 || actual[0] != value {
					t.Errorf("%s differs from wire golden", name)
				}
			}
			if want.ArtifactBytes > 0 && (w.Body.Len() != want.ArtifactBytes || w.Body.String() != want.Body) {
				t.Fatal("release content differs from the frozen bytes")
			}
		})
	}
}

func replayV2Wire(h *authTest, v browserExchange) *httptest.ResponseRecorder {
	h.t.Helper()
	switch v.Name {
	case "me-missing-bearer", "allow-only-routed-method", "allow-current-delete":
		return h.protected(v.Method, v.Path, "", "")
	case "allow-v1-release-get":
		return h.protected(v.Method, "/v1/releases/metadata/timestamp.json", "", "")
	case "v1-fixture-invalid-credentials":
		h.server.V1LoginFixture = v1FixtureLogin{}
		r, w := h.req("POST", "/v1/sessions", `{"username":"fixture","password":"invalid"}`, "", nil)
		h.server.FixtureHandler().ServeHTTP(w, r)
		return w
	case "target-quota":
		h.server.Config.DeliveryIngress = svc.NewAdmission(svc.AdmissionConfig{Window: time.Hour, PerAccount: 1, PerDevice: 1}, &clock{now: qaUTC})
	case "refresh-origin-admission-before-dispatch":
		h.server.Config.LoginIngress = svc.NewAdmission(svc.AdmissionConfig{Window: time.Second, PerSource: 1}, &clock{now: qaUTC})
	}
	if strings.HasPrefix(v.Path, "/v1/releases/targets/") {
		return replayReleaseWire(h, v)
	}
	if strings.HasPrefix(v.Path, "/v2/admin/") {
		s := h.issueSession(false, "new")
		token, body := s.AccessToken, v.Request
		if v.Name != "admin-reset-forbidden" {
			token = h.issueSession(false, "admin").AccessToken
		}
		if v.Method == "POST" && body == "" {
			body = qaReason
		}
		h.repo.audit.SetUnavailable(v.Name == "admin-reset-audit-outage")
		return h.protected(v.Method, strings.Replace(v.Path, "{discordId}", qaAccount, 1), body, token)
	}
	s := h.issueSession(true, "new")
	switch v.Name {
	case "me", "revoke":
		return h.protected(v.Method, v.Path, "", s.AccessToken)
	case "me-invalidated-bearer":
		checkV2Wire(h.t, h.protected("DELETE", qaCurrent, "", s.AccessToken), 204, "", 0)
		return h.protected(v.Method, v.Path, "", s.AccessToken)
	case "active-bearer-role-withdrawn":
		h.discord.members[qaAccount] = false
		return h.protected(v.Method, v.Path, "", s.AccessToken)
	case "refresh":
		w := h.refresh(s.RefreshToken)
		h.sessionShape(w, true)
		return w
	case "refresh-predecessor-replayed":
		checkV2Wire(h.t, h.refresh(s.RefreshToken), 200, "", 0)
		return h.refresh(s.RefreshToken)
	case "refresh-origin-proven-uncommitted":
		h.repo.v2CommitFault = "rollback"
	case "refresh-origin-unknown-commit":
		h.repo.v2CommitFault = "unknown"
	case "refresh-definitive-denial":
		h.discord.members[qaAccount] = false
	case "refresh-origin-admission-before-dispatch":
		body := h.refreshBody(s.RefreshToken, qaDeviceKey(false))
		sameSource := func(r *http.Request) { r.RemoteAddr = "198.51.100.254:9001" }
		checkV2Wire(h.t, h.request("POST", qaRefresh, "{}", "", sameSource), 400, "invalid_request", 603)
		w := h.request("POST", qaRefresh, body, "", sameSource)
		checkV2Wire(h.t, h.request("POST", qaRefresh, body, ""), 200, "", 0)
		return w
	default:
		h.t.Fatalf("unhandled wire fixture %s", v.Name)
	}
	return h.refresh(s.RefreshToken)
}

func replayReleaseWire(h *authTest, v browserExchange) *httptest.ResponseRecorder {
	h.t.Helper()
	s := h.issueSession(false, "new")
	f := newReleaseFixture(h.t)
	inv, in := f.activate(h, "")
	path := releasePath(in)
	switch v.Name {
	case "target-forbidden":
		h.discord.roles[qaAccount] = []string{"1"}
	case "target-invalidated":
		onSecondMembership(h, func() { checkV2Wire(h.t, h.protected("DELETE", qaCurrent, "", s.AccessToken), 204, "", 0) })
	case "target-snapshot-changed":
		onSecondMembership(h, func() { releaseMust(h.t, inv.Activate(h.t.Context(), []svc.ReleaseInput{f.input(2, "")})) })
	case "target-quota":
		checkV2Wire(h.t, h.protected("GET", qaMe, "", s.AccessToken), 200, "", 0)
	case "exact-target-byte-response":
	default:
		h.t.Fatalf("unhandled release wire fixture %s", v.Name)
	}
	w := h.protected("GET", path, "", s.AccessToken)
	if v.Status != 200 && (strings.Contains(w.Body.String(), "owned-binary") || w.Header().Get("Content-Length") != "") {
		h.t.Fatal("release denial exposed artifact bytes or length")
	}
	return w
}

func TestV2RemainingRequestPayloadGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]struct{ Name, Schema, JSON, Error string }](t, "json")
	for _, v := range vectors {
		if !strings.HasPrefix(v.Name, "challenge-refresh") && v.Schema != "RefreshExchange" && v.Schema != "Reason" {
			continue
		}
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			want, path, token := 400, qaChallenge, ""
			switch v.Schema {
			case "ChallengeRequest":
				if v.Error == "" {
					want = 201
				}
			case "RefreshExchange":
				path = qaRefresh
				if v.Error == "" {
					want = 401 // Valid JSON with a fixture proof for an unknown challenge.
				}
			case "Reason":
				path = qaAdmin + "devices/hwid-reset"
				if v.Error == "" {
					want = 204
					h.issueSession(false, "new")
					token = h.issueSession(false, "admin").AccessToken
				}
			}
			checkV2Wire(t, h.protected("POST", path, v.JSON, token), want, "", 0)
		})
	}
}

func TestV2RemainingIngressGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]struct {
		Name, Method, Target, Expected, ContentType, ContentEncoding  string
		Line, HeaderBytes, FieldCount, Version, AuthFields, BodyBytes int
		Hosts                                                         *int
		TLS                                                           *bool
		InvalidPseudo, AmbiguousFraming, CombinedAuth, Range          bool
	}](t, "ingress")
	for _, v := range vectors {
		if strings.HasPrefix(v.Name, "callback-") || strings.HasPrefix(v.Name, "start-") ||
			strings.HasPrefix(v.Name, "confirm-") || strings.HasPrefix(v.Name, "approve-") || strings.HasPrefix(v.Name, "reject-") {
			continue
		}
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			path, method := v.Target, v.Method
			if path == "" {
				path = qaChallenge
			}
			if method == "" {
				method = "POST"
			}
			body := jsonText(map[string]string{"operation": "refresh", "devicePublicKey": sha64("device")})
			if strings.HasPrefix(v.Target, "/v2/admin/") {
				body = qaReason
			}
			if method == "GET" && v.BodyBytes == 0 {
				body = ""
			}
			if v.BodyBytes > len(body) {
				body += strings.Repeat(" ", v.BodyBytes-len(body))
			}
			r, w := h.req(method, qaChallenge, body, "", nil)
			r.URL.Path, r.RequestURI = path, path
			if v.Name == "get-body" {
				r, w = h.req(method, path, "x", "", nil)
			}
			if v.ContentType != "" {
				r.Header.Set("Content-Type", v.ContentType)
			}
			if v.ContentEncoding != "" {
				r.Header.Set("Content-Encoding", v.ContentEncoding)
			}
			if v.Line > 0 {
				r.URL.Path = "/" + strings.Repeat("x", v.Line-len(method)-len("  HTTP/1.1\r\n")-1)
				r.RequestURI = r.URL.Path
			}
			if v.Version == 2 {
				r.Proto, r.ProtoMajor, r.ProtoMinor = "HTTP/2.0", 2, 0
			}
			for i := 0; v.FieldCount > 0 && 1+len(r.Header) < v.FieldCount; i++ {
				r.Header.Set(fmt.Sprintf("X-QA-%02d", i), "x")
			}
			if v.HeaderBytes != 0 {
				n := len(method) + len(r.RequestURI) + len("  HTTP/1.1\r\nHost: \r\n\r\n") + len(r.Host)
				for key, values := range r.Header {
					for _, value := range values {
						n += len(key) + len(value) + len(": \r\n")
					}
				}
				r.Header.Set("X-Pad", strings.Repeat("x", v.HeaderBytes-n-len("X-Pad: \r\n")))
			}
			if v.Hosts != nil {
				if *v.Hosts == 0 {
					r.Host = ""
				} else if *v.Hosts == 2 {
					r.Header.Add("Host", "other.example")
				}
			}
			// Malformed pseudo-fields have no net/http handler representation.
			// Check the same invalid authority when exposed as an app request.
			if v.InvalidPseudo {
				r.Host = "invalid.example"
			}
			if v.AmbiguousFraming {
				r.TransferEncoding = []string{"chunked"}
			}
			for range v.AuthFields {
				r.Header.Add("Authorization", "Bearer fake")
			}
			if v.CombinedAuth {
				r.Header.Set("Authorization", "Bearer a, Bearer b")
			}
			if v.Range {
				r.Header.Set("Range", "bytes=0-1")
			}
			if v.TLS != nil && !*v.TLS {
				r.TLS = nil
			}
			want, _ := strconv.Atoi(v.Expected)
			switch v.Expected {
			case "closed":
				want = 400
			case "admitted":
				switch {
				case v.Line != 0:
					want = 404 // Parsing succeeds and routing rejects the synthetic path.
				case path == qaMe || strings.HasPrefix(v.Target, "/v2/admin/"):
					want = 401 // Valid ingress without a bearer.
				default:
					want = 201
				}
			}
			h.server.QAHandler().ServeHTTP(w, r)
			checkV2Wire(t, w, want, "", 0)
		})
	}
}

func TestV2RoleMatrixAndAdminInspection(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(false, "new")
	admin := h.issueSession(false, "admin")
	for _, tc := range []struct{ role, grants string }{
		{"1", `["stable"]`}, {"2", `["stable","beta"]`}, {"3", `["stable","beta","dev"]`},
		{"4", `["stable","beta","dev"]`}, {"90", `[]`},
	} {
		t.Run(tc.role, func(t *testing.T) {
			h.discord.roles[qaAccount] = []string{tc.role}
			w := h.protected("GET", qaMe, "", s.AccessToken)
			checkV2Wire(t, w, 200, "", 0)
			body := dto[map[string]json.RawMessage](t, w)
			if len(body) != 4 || string(body["entitlements"]) != tc.grants || string(body["account"]) != jsonText(qaAccount) ||
				string(body["device"]) != jsonText(s.Device) || string(body["expiresAt"]) != jsonText(s.ExpiresAt.Format(time.RFC3339)) {
				t.Fatal("Me fields or ordered grants differ")
			}
		})
	}
	w := h.protected("GET", qaAdmin+"devices", "", admin.AccessToken)
	checkV2Wire(t, w, 200, "", 0)
	devices := dto[struct{ Devices []map[string]any }](t, w).Devices
	if len(devices) != 1 || len(devices[0]) != 4 || devices[0]["id"] != s.Device || devices[0]["hwidRegistered"] != true ||
		devices[0]["revoked"] != false || devices[0]["registeredAt"] != qaUTC.Format(time.RFC3339) {
		t.Fatal("device inspection leaked extra fields or returned the wrong binding")
	}
	last := h.repo.browserLog[len(h.repo.browserLog)-1]
	if last.Action != "admin.devices" || last.Outcome != "allow" || last.RequestID != w.Header().Get("X-Request-ID") {
		t.Fatal("device inspection did not commit its audit")
	}
	h.repo.audit.SetUnavailable(true)
	checkV2Wire(t, h.protected("GET", qaAdmin+"devices", "", admin.AccessToken), 503, "not_ready", 602)
}

func TestV2RefreshProviderOutageDoesNotSpendPredecessor(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	poll := h.refreshBody(s.RefreshToken, qaDeviceKey(false))
	h.discord.check = func(context.Context, string) error { return svc.ErrUnavailable }
	checkV2Wire(t, h.request("POST", qaRefresh, poll, ""), 503, "refresh_not_committed", 602)
	h.discord.check = nil
	checkV2Wire(t, h.request("POST", qaRefresh, poll, ""), 401, "authentication_failed", 301)
	checkV2Wire(t, h.refresh(s.RefreshToken), 200, "", 0)
}

func TestV2RemainingResponsePayloadGoldens(t *testing.T) {
	vectors := loadBrowserGolden[[]struct{ Name, Schema, JSON, Error string }](t, "json")
	for _, v := range vectors {
		switch v.Schema {
		case "RotatedSession", "Me", "Devices", "Error":
		default:
			continue
		}
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			if v.Schema == "Error" {
				checkV2Wire(t, h.protected("GET", qaMe, "", ""), 401, "unauthenticated", 302)
				return
			}
			account, which := qaAccount, "new"
			if v.Name == "me-upper-id-boundary" {
				account, which = "18446744073709551615", "upper-id"
			}
			s := h.issueSession(true, which)
			switch v.Schema {
			case "RotatedSession":
				w := h.refresh(s.RefreshToken)
				checkV2Wire(t, w, 200, "", 0)
				h.sessionShape(w, true)
				r := dto[svc.AuthResult](t, w)
				if r.Account != s.Account || r.Device != s.Device || r.AccessToken == s.AccessToken || r.RefreshToken == s.RefreshToken {
					t.Fatal("rotation did not issue both successor credentials for the same device")
				}
			case "Me":
				expected := []string{"stable", "beta", "dev"}
				if v.Name == "me-empty-grant" {
					h.discord.roles[qaAccount] = nil
					expected = expected[:0]
				}
				w := h.protected("GET", qaMe, "", s.AccessToken)
				checkV2Wire(t, w, 200, "", 0)
				doc := dto[map[string]json.RawMessage](t, w)
				if len(doc) != 4 || string(doc["account"]) != jsonText(account) || string(doc["device"]) != jsonText(s.Device) ||
					string(doc["entitlements"]) != jsonText(expected) || string(doc["expiresAt"]) != jsonText(s.ExpiresAt.Format(time.RFC3339)) {
					t.Fatal("Me output differs from the closed canonical schema")
				}
			case "Devices":
				admin := h.issueSession(false, "admin")
				w := h.protected("GET", qaAdmin+"devices", "", admin.AccessToken)
				checkV2Wire(t, w, 200, "", 0)
				doc := dto[map[string][]map[string]any](t, w)
				devices := doc["devices"]
				if len(doc) != 1 || len(devices) != 1 || len(devices[0]) != 4 || devices[0]["id"] != s.Device ||
					devices[0]["registeredAt"] != qaUTC.Format(time.RFC3339) || devices[0]["hwidRegistered"] != true || devices[0]["revoked"] != false {
					t.Fatal("device inspection failed the closed schema")
				}
			}
		})
	}
}

func TestV2ColdStartupChargesSixHandlerRequests(t *testing.T) {
	h := newAuthTest(t)
	h.server.Config.DeliveryIngress = svc.NewAdmission(svc.AdmissionConfig{PerAccount: 6, PerDevice: 6}, &clock{now: qaUTC})
	s := h.issueSession(false, "new")
	_, in := newReleaseFixture(t).activate(h, "")
	for _, path := range []string{qaMe, "/v1/releases/metadata/timestamp.json", "/v1/releases/metadata/1.snapshot.json",
		"/v1/releases/metadata/1.targets.json", "/v1/releases/metadata/1.dev.json", releasePath(in)} {
		checkV2Wire(t, h.protected("GET", path, "", s.AccessToken), 200, "", 0)
	}
	checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 429, "rate_limited", 601)
}
