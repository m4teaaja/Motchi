package http_test

import (
	"encoding/base64"
	"encoding/json"
	"fmt"
	"html"
	"net/url"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"testing"
	"unicode"
	"unicode/utf8"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

const callbackPath = "/v2/sessions/discord/callback"
const (
	startPath            = "/v2/sessions/discord/start"
	confirmPath          = "/v2/sessions/discord/confirm"
	refreshPath          = "/v2/sessions/refresh"
	startCSP             = "default-src 'none'; form-action 'self' https://discord.com; frame-ancestors 'none'; base-uri 'none'"
	confirmCSP           = "default-src 'none'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'"
	formMime             = "application/x-www-form-urlencoded"
	browserFixtureOrigin = "https://motchi.example"
	providerLocation     = "https://discord.com/oauth2/authorize?client_id=123456789012345678&code_challenge=JiYmJiYmJiYmJiYmJiYmJiYmJiYmJiYmJiYmJiYmJiY&code_challenge_method=S256&redirect_uri=https%3A%2F%2Fmotchi.example%2Fv2%2Fsessions%2Fdiscord%2Fcallback&response_type=code&scope=identify&state=IyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyM"
	startHTML            = "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>Motchi sign-in</title><form method=\"post\" action=\"/v2/sessions/discord/start\"><label>Enter the start code shown in Motchi on this computer <input name=\"code\" autocomplete=\"off\" required></label><button>Open Discord</button></form></html>"
	callbackHTML         = "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>Confirm Motchi sign-in</title><form method=\"post\" action=\"/v2/sessions/discord/confirm\"><p>Continue only if you started this sign-in in Motchi on this computer. Use the confirmation code displayed in that helper.</p><label>Confirmation code <input name=\"code\" autocomplete=\"off\" required></label><button>Confirm this device</button></form></html>"
	waitingHTML          = "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>Verify Discord account</title><p>Waiting for Discord account verification.</p><a href=\"/v2/sessions/discord/callback\">Check account</a></html>"
	accountHTML          = "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>Approve Discord account</title><p>Approve only your intended Discord account.</p><p>@%s (Discord ID %s)</p><form method=\"post\" action=\"/v2/sessions/discord/confirm\"><input type=\"hidden\" name=\"claimToken\" value=\"%s\"><button name=\"approve\" value=\"%s\">Approve this account</button><button name=\"reject\" value=\"%s\">Reject this account</button></form></html>"
)

var browserForm = regexp.MustCompile(`^code=[0-9ABCDEFGHJKMNPQRSTVWXYZ]{12}$`)
var discordAccountID = regexp.MustCompile(`^[1-9][0-9]{0,19}$`)
var settingBinding = regexp.MustCompile(`^__Host-motchi-discord=([A-Za-z0-9_-]{43}); Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age=([1-9][0-9]{0,2})$`)

const clearBinding = "__Host-motchi-discord=; Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age=0"

func browserRoute(path string) bool {
	return path == callbackPath || path == startPath || path == confirmPath
}

func validDiscordID(id string) bool {
	_, err := strconv.ParseUint(id, 10, 64)
	return err == nil && discordAccountID.MatchString(id)
}

func accountDecisionForm(body string) bool {
	fields, hasTokenField := strings.CutPrefix(body, "claimToken=")
	token, decision, _ := strings.Cut(fields, "&")
	action, id, _ := strings.Cut(decision, "=")
	return hasTokenField && canonicalBrowserToken(token) && (action == "approve" || action == "reject") && validDiscordID(id)
}

type exchangeV2 struct {
	Target, Diagnostic, RefreshRetry         string
	Name, Method, Path, Request, Body, Error string
	AccountID, AccountUsername, ClaimToken   string
	ProviderOutcome                          string
	Status, Startup, ArtifactBytes           int
	Headers                                  map[string]string
}

func contentSchema(t *testing.T, m map[string]any) string {
	t.Helper()
	return refName(obj(t, obj(t, m["content"], "content")["application/json"], "JSON")["schema"])
}

func checkExchange(t *testing.T, v exchangeV2, api, legacy map[string]any, schemas v2Schemas) string {
	t.Helper()
	spec := api
	callback := v.Path == callbackPath
	browser := browserRoute(v.Path)
	if strings.HasPrefix(v.Path, "/v1/") {
		spec = legacy
	}
	if !browser && v.Status >= 300 && v.Status < 400 {
		if v.Startup != 504 {
			return "mapping"
		}
		return "redirect_refused"
	}
	item := obj(t, obj(t, spec["paths"], "paths")[v.Path], v.Path)
	method := strings.ToLower(v.Method)
	if v.Status == 405 {
		if _, supported := item[method]; supported {
			return "method_status"
		}
		var allowed []string
		for _, candidate := range []string{"delete", "get", "head", "options", "patch", "post", "put", "trace"} {
			if _, supported := item[candidate]; supported {
				allowed = append(allowed, strings.ToUpper(candidate))
			}
		}
		sort.Strings(allowed)
		if len(allowed) == 0 || v.Headers["Allow"] != strings.Join(allowed, ", ") {
			return "headers"
		}
		method = strings.ToLower(allowed[0])
	} else if _, has := v.Headers["Allow"]; has {
		return "headers"
	}
	op := obj(t, item[method], method)
	responses := obj(t, op["responses"], "responses")
	rawResponse := responses[strconv.Itoa(v.Status)]
	if rawResponse == nil && v.Path == refreshPath {
		return "refresh_ambiguous"
	}
	if rawResponse == nil && v.Status == 405 && strings.HasPrefix(v.Path, "/v1/") {
		// For unsupported methods, the frozen V1 compatibility document
		// defines a router response outside the OpenAPI GET operation.
		rawResponse = map[string]any{"x-error": "method_not_allowed"}
	}
	r := obj(t, rawResponse, "status")
	components := obj(t, spec["components"], "components")
	if ref := refName(r); ref != "" {
		r = obj(t, obj(t, components["responses"], "responses")[ref], "error response")
	}
	if browser {
		wantReferrer := "no-referrer"
		if v.Status == 200 {
			wantReferrer = "same-origin"
		}
		if v.Headers["Referrer-Policy"] != wantReferrer {
			return "headers"
		}
		switch v.Diagnostic {
		case "", v.Path + " accepted", v.Path + " completed", v.Path + " completion", v.Path + " malformed":
		default:
			return "callback_log"
		}
	}
	h := v.Headers
	common := requestIDRE.MatchString(h["X-Request-ID"]) && h["Cache-Control"] == "no-store" && h["X-Content-Type-Options"] == "nosniff"
	if !common {
		return "headers"
	}
	retry := h["Retry-After"]
	if v.ProviderOutcome != "" {
		failures := obj(t, op["x-motchi-provider-failures"], "provider failures")
		result := obj(t, failures[v.ProviderOutcome], v.ProviderOutcome)
		status, retryAfter := providerFailureStatus(v.ProviderOutcome)
		if status != v.Status || integer(result, "status") != status {
			return "provider_mapping"
		}
		if retryAfter == 0 {
			if result["retryAfter"] != nil {
				return "provider_mapping"
			}
		} else if integer(result, "retryAfter") != retryAfter || retry != strconv.Itoa(retryAfter) {
			return "provider_mapping"
		}
	}
	if v.Status == 429 || v.Status == 503 {
		n, err := strconv.Atoi(retry)
		if err != nil || n < 1 || n > 3600 || strconv.Itoa(n) != retry {
			return "headers"
		}
	} else if v.Status == 202 {
		if retry != "10" {
			return "headers"
		}
	} else if _, has := h["Retry-After"]; has {
		return "headers"
	}
	_, challenge := h["WWW-Authenticate"]
	if r["x-error"] == "unauthenticated" {
		if h["WWW-Authenticate"] != "Bearer" {
			return "headers"
		}
	} else if challenge {
		return "headers"
	}
	if v.Status == 303 && v.Path == startPath && v.Method == "POST" {
		if h["Location"] != providerLocation || h["Content-Type"] != "" {
			return "headers"
		}
		binding := settingBinding.FindStringSubmatch(h["Set-Cookie"])
		if len(binding) != 3 {
			return "headers"
		}
		age, _ := strconv.Atoi(binding[2])
		if !canonicalBrowserToken(binding[1]) || age > 120 {
			return "headers"
		}
		if !browserForm.MatchString(v.Request) || v.Body != "" || v.Startup != 0 || v.ArtifactBytes != 0 {
			return "browser_form"
		}
		return ""
	}
	if v.Status == 303 && callback {
		if h["Location"] != callbackPath || h["Content-Type"] != "" {
			return "headers"
		}
		_, queried := strings.CutPrefix(v.Target, callbackPath+"?")
		if !queried || v.Body != "" || v.Request != "" || v.Startup != 0 || v.ArtifactBytes != 0 {
			return "callback_response"
		}
		return ""
	}
	if _, has := h["Location"]; has {
		return "headers"
	}
	if browser && v.Status == 200 {
		want := callbackHTML
		wantCSP := confirmCSP
		switch v.Path {
		case startPath:
			want = startHTML
			wantCSP = startCSP
		case confirmPath:
			want = waitingHTML
		case callbackPath:
			if v.AccountID != "" && validDiscordID(v.AccountID) {
				if !canonicalBrowserToken(v.ClaimToken) {
					return "callback_response"
				}
				want = fmt.Sprintf(accountHTML, html.EscapeString(v.AccountUsername), v.AccountID, v.ClaimToken, v.AccountID, v.AccountID)
			}
		}
		validRequest := v.Request == ""
		if v.Path == confirmPath {
			validRequest = v.Method == "POST" && browserForm.MatchString(v.Request)
		}
		if v.Target != "" && v.Target != v.Path || v.Body != want ||
			!validRequest || v.Startup != 0 || v.ArtifactBytes != 0 {
			return "callback_response"
		}
		if h["Content-Type"] != "text/html; charset=utf-8" || h["Content-Security-Policy"] != wantCSP || h["Set-Cookie"] != "" {
			return "headers"
		}
		return ""
	}

	if v.Path == confirmPath && v.Status == 204 {
		if h["Set-Cookie"] != clearBinding || h["Content-Type"] != "" {
			return "headers"
		}
		if !accountDecisionForm(v.Request) || v.Body != "" || v.Startup != 0 || v.ArtifactBytes != 0 {
			return "browser_form"
		}
		return ""
	}

	if v.Status >= 400 {
		if v.Path == confirmPath && v.Status == 401 && h["Set-Cookie"] != "" {
			return "headers"
		}
		if v.ArtifactBytes != 0 {
			return "artifact_leak"
		}
		if h["Content-Type"] != "application/json" {
			return "headers"
		}
		wireSchemas := schemas
		if strings.HasPrefix(v.Path, "/v1/") {
			wireSchemas = v2Schemas{"Error": load(t, "error-v1.schema.json")}
		}
		parsed, err := wireSchemas.validate(v.Body, "Error", 1024)
		if err != nil {
			return strictjson.Rule(err)
		}
		body := obj(t, parsed, "body")
		if body["requestId"] != h["X-Request-ID"] {
			return "request_id"
		}
		mapping := map[string]int{"invalid_credentials": 301, "authentication_failed": 301, "unauthenticated": 302, "forbidden": 401, "rate_limited": 601, "not_ready": 602, "refresh_not_committed": 602, "refresh_outcome_unknown": 301}
		startup := mapping[r["x-error"].(string)]
		if startup == 0 {
			startup = 603
		}
		if strings.HasPrefix(v.Path, "/v2/") && integer(r, "x-startup-code") != startup {
			t.Fatal("OpenAPI Startup mapping differs from V2")
		}
		if body["error"] != r["x-error"] || v.Startup != startup {
			return "mapping"
		}
		return ""
	}
	var request any
	if rb, ok := op["requestBody"]; ok {
		var err error
		request, err = schemas.validate(v.Request, contentSchema(t, obj(t, rb, "requestBody")), 16384)
		if err != nil {
			return strictjson.Rule(err)
		}
	} else if v.Request != "" {
		return "unexpected_body"
	}
	if v.Status == 202 {
		if _, has := h["Content-Type"]; has {
			return "headers"
		}
		if v.Body != "" || v.ArtifactBytes != 0 || v.Startup != 0 {
			return "unexpected_body"
		}
		return ""
	}
	if v.Status == 204 {
		if v.Body != "" {
			return "unexpected_body"
		}
		return ""
	}
	if strings.HasPrefix(v.Path, "/v1/releases/targets/") {
		length, err := strconv.Atoi(h["Content-Length"])
		if h["Content-Type"] != "application/octet-stream" || err != nil || len(v.Body) != length || v.ArtifactBytes != length {
			return "artifact_length"
		}
		return ""
	}
	if h["Content-Type"] != "application/json" {
		return "headers"
	}
	parsed, err := schemas.validate(v.Body, contentSchema(t, r), 4096)
	if err != nil {
		return strictjson.Rule(err)
	}
	if v.Path == "/v2/sessions/discord" {
		remember := obj(t, request, "request")["remember"] == true
		_, issued := obj(t, parsed, "response")["refreshToken"]
		if remember != issued {
			return "remember_policy"
		}
	}
	return ""
}

func canonicalBrowserToken(value string) bool {
	raw, err := base64.RawURLEncoding.Strict().DecodeString(value)
	return err == nil && len(raw) == 32 && base64.RawURLEncoding.EncodeToString(raw) == value
}

func refreshRetry(status int, wireResult string) string {
	if wireResult != "" {
		return "interactive"
	}
	switch status {
	case 200:
		return "rotated"
	case 403:
		return "denied"
	case 429, 503:
		return "remembered"
	default:
		return "interactive"
	}
}

func TestV2ExchangesGoldens(t *testing.T) {
	api, legacy, schemas := load(t, "openapi-v2.json"), load(t, "openapi-v1.json"), schemasV2(t)
	var fixtures []exchangeV2
	v2Fixtures(t, "exchanges", &fixtures)
	for _, f := range fixtures {
		t.Run(f.Name, func(t *testing.T) {
			got := checkExchange(t, f, api, legacy, schemas)
			if got != f.Error {
				t.Fatalf("got %q, want %q", got, f.Error)
			}
			if f.Path == refreshPath && refreshRetry(f.Status, got) != f.RefreshRetry {
				t.Errorf("refresh recovery: got %s, want %s", refreshRetry(f.Status, got), f.RefreshRetry)
			}
		})
	}
}

type ingressV2 struct {
	Name, Expected, Origin, BrowserCookie, FormBody                      string
	CookieFields, OriginFields                                           int
	TLS                                                                  bool
	Method, Target, ContentType, ContentEncoding                         string
	Version, Hosts, AuthFields, Line, HeaderBytes, FieldCount, BodyBytes int
	InvalidPseudo, AmbiguousFraming, CombinedAuth, Range                 bool
}

func checkIngress(t *testing.T, r ingressV2, api map[string]any) string {
	t.Helper()
	limits := obj(t, api["x-motchi-limits"], "limits")
	if !r.TLS {
		return "closed"
	}
	path, query, hasQuery := strings.Cut(r.Target, "?")
	callback := path == callbackPath && r.Method == "GET"
	lineCap := integer(limits, "request_line_bytes")
	if callback {
		lineCap = integer(limits, "callback_request_line_bytes")
	}
	if r.Line > lineCap || r.HeaderBytes > integer(limits, "request_header_bytes") ||
		r.FieldCount > integer(limits, "request_header_count") {
		return "431"
	}
	if r.Hosts != 1 || r.AuthFields > 1 || r.CombinedAuth || r.AmbiguousFraming || r.Range || r.Version == 2 && r.InvalidPseudo {
		return "400"
	}
	if !strings.HasPrefix(path, "/") || strings.ContainsAny(path, "%\\#") || strings.Contains(r.Target, "#") || hasQuery && !callback {
		return "400"
	}
	for _, c := range r.Target {
		if c < 0x21 || c > 0x7e {
			return "400"
		}
	}
	for _, part := range strings.Split(path[1:], "/") {
		if part == "" || part == "." || part == ".." {
			return "400"
		}
	}
	if browserRoute(path) && (r.AuthFields != 0 || r.CookieFields > 1 ||
		r.CookieFields == 1 && !canonicalBrowserToken(r.BrowserCookie)) {
		return "400"
	}
	if callback {
		if hasQuery {
			if _, ok := callbackFields(query, integer(limits, "callback_decoded_code_bytes")); !ok {
				return "400"
			}
		}
	}
	const prefix = "/v2/admin/accounts/"
	if strings.HasPrefix(path, prefix) {
		id, suffix, _ := strings.Cut(strings.TrimPrefix(path, prefix), "/")
		if id == "" || id[0] == '0' || strings.ContainsFunc(id, func(r rune) bool { return r < '0' || r > '9' }) {
			return "404"
		}
		if _, err := strconv.ParseUint(id, 10, 64); err != nil {
			return "404"
		}
		path = prefix + "{discordId}/" + suffix
	}
	item, ok := obj(t, api["paths"], "paths")[path].(map[string]any)
	if !ok {
		return "404"
	}
	if _, ok := item[strings.ToLower(r.Method)]; !ok {
		return "405"
	}
	if browserRoute(path) && r.Method == "POST" {
		limit := integer(limits, "browser_form_bytes")
		validForm := browserForm.MatchString(r.FormBody)
		if path == confirmPath {
			limit = integer(limits, "browser_confirm_form_bytes")
			validForm = validForm || accountDecisionForm(r.FormBody)
		}
		if r.BodyBytes > limit {
			return "413"
		}
		if r.ContentEncoding != "" || r.ContentType != formMime {
			return "415"
		}
		if r.OriginFields != 1 || r.Origin != browserFixtureOrigin || r.BodyBytes != len(r.FormBody) || !validForm {
			return "400"
		}
		return "admitted"
	}
	if r.BodyBytes > integer(limits, "request_json_bytes") {
		return "413"
	}
	if r.ContentEncoding != "" || r.Method == "POST" && r.ContentType != "application/json" {
		return "415"
	}
	if r.Method != "POST" && r.BodyBytes != 0 {
		return "400"
	}
	return "admitted"
}

// Split before decoding to keep escaped delimiters inside their original fields.
func callbackFields(query string, codeCap int) (map[string]string, bool) {
	fields := map[string]string{}
	for _, pair := range strings.Split(query, "&") {
		rawName, rawValue, found := strings.Cut(pair, "=")
		name, nameErr := url.QueryUnescape(rawName)
		value, valueErr := url.QueryUnescape(rawValue)
		_, duplicate := fields[name]
		if !found || nameErr != nil || valueErr != nil || duplicate || !utf8.ValidString(value) ||
			strings.ContainsFunc(value, unicode.IsControl) {
			return nil, false
		}
		switch name {
		case "code", "error", "iss", "state":
			fields[name] = value
		default:
			return nil, false
		}
	}
	state := fields["state"]
	decodedState, err := base64.RawURLEncoding.Strict().DecodeString(state)
	if len(fields) != 3 || fields["iss"] != "https://discord.com" || err != nil || len(decodedState) != 32 {
		return nil, false
	}
	code, hasCode := fields["code"]
	if hasCode {
		return fields, len(code) > 0 && len(code) <= codeCap
	}
	return fields, fields["error"] == "access_denied"
}

func TestV2IngressGoldens(t *testing.T) {
	api := load(t, "openapi-v2.json")
	rawLimits := obj(t, api["x-motchi-limits"], "limits")
	for name, want := range map[string]int{"request_line_bytes": 256, "request_header_bytes": 16384, "request_header_count": 64,
		"request_json_bytes": 16384, "response_json_bytes": 4096, "error_body_bytes": 1024, "json_max_depth": 12,
		"callback_request_line_bytes": 8192, "callback_decoded_code_bytes": 2048, "discord_poll_seconds": 10,
		"browser_form_bytes": 17, "browser_confirm_form_bytes": 83} {
		if got := integer(rawLimits, name); got != want {
			t.Fatalf("%s: got %d want %d", name, got, want)
		}
	}
	var fixtures []json.RawMessage
	v2Fixtures(t, "ingress", &fixtures)
	// Apply defaults independently, preserving explicit zero and false values.
	for _, f := range fixtures {
		r := ingressV2{TLS: true, Method: "POST", Target: "/v2/sessions/discord", ContentType: "application/json",
			Version: 1, Hosts: 1, Line: 37, HeaderBytes: 180, FieldCount: 3, BodyBytes: 350}
		dec := json.NewDecoder(strings.NewReader(string(f)))
		dec.DisallowUnknownFields()
		if err := dec.Decode(&r); err != nil {
			t.Fatal(err)
		}
		t.Run(r.Name, func(t *testing.T) {
			if got := checkIngress(t, r, api); got != r.Expected {
				t.Fatalf("got %q, want %q", got, r.Expected)
			}
		})
	}
}
