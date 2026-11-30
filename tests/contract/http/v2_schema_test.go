package http_test

import (
	"encoding/base64"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

func v2Fixtures(t *testing.T, name string, dest any) {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(dir, "fixtures", "v2", name+".json"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := strictjson.Parse(raw, 1<<20, 32); err != nil {
		t.Fatal(err)
	}
	dec := json.NewDecoder(strings.NewReader(string(raw)))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dest); err != nil {
		t.Fatal(err)
	}
}

type v2Schemas map[string]any

func schemasV2(t *testing.T) v2Schemas {
	return obj(t, obj(t, load(t, "openapi-v2.json")["components"], "components")["schemas"], "schemas")
}

func refName(s any) string {
	m, _ := s.(map[string]any)
	ref, _ := m["$ref"].(string)
	return ref[strings.LastIndex(ref, "/")+1:]
}

func integer(s map[string]any, k string) int {
	n, _ := s[k].(json.Number)
	v, _ := n.Int64()
	return int(v)
}

func names(v any) []string {
	var out []string
	for _, s := range v.([]any) {
		out = append(out, s.(string))
	}
	return out
}

func (schemas v2Schemas) validate(raw string, name string, limit int) (any, error) {
	v, err := strictjson.Parse([]byte(raw), limit, 12)
	if err != nil {
		return nil, err
	}
	if unpairedEscape(raw) {
		return nil, strictjson.Fail("invalid_unicode", "unpaired surrogate")
	}
	return v, schemas.check(v, schemas[name].(map[string]any), name)
}

// encoding/json accepts unpaired UTF-16 escapes, so check escaped code units before schema validation.
func unpairedEscape(raw string) bool {
	for i := 0; i < len(raw); i++ {
		if raw[i] != '\\' {
			continue
		}
		i++
		if i+4 >= len(raw) || raw[i] != 'u' {
			continue
		}
		n, _ := strconv.ParseUint(raw[i+1:i+5], 16, 16)
		i += 4
		if n >= 0xdc00 && n <= 0xdfff {
			return true
		}
		if n < 0xd800 || n > 0xdbff {
			continue
		}
		if i+6 >= len(raw) || raw[i+1:i+3] != "\\u" {
			return true
		}
		next, _ := strconv.ParseUint(raw[i+3:i+7], 16, 16)
		if next < 0xdc00 || next > 0xdfff {
			return true
		}
		i += 6
	}
	return false
}

func (schemas v2Schemas) check(v any, s map[string]any, where string) error {
	bad := func(rule string) error { return strictjson.Fail(rule, "%s", where) }
	if name := refName(s); name != "" {
		return schemas.check(v, schemas[name].(map[string]any), where)
	}
	if variants, ok := s["oneOf"].([]any); ok {
		matched := 0
		for _, part := range variants {
			if schemas.check(v, part.(map[string]any), where) == nil {
				matched++
			}
		}
		if matched != 1 {
			return bad("no_variant")
		}
		return nil
	}
	switch s["type"] {
	case "object":
		if s["additionalProperties"] != false {
			return bad("schema_not_closed")
		}
		props := s["properties"].(map[string]any)
		keys := names(s["required"])
		var optional []string
		for k := range props {
			found := false
			for _, req := range keys {
				if k == req {
					found = true
					break
				}
			}
			if !found {
				optional = append(optional, k)
			}
		}
		m, err := strictjson.Object(v, where, keys, optional...)
		if err != nil {
			return err
		}
		for k, val := range m {
			if err := schemas.check(val, props[k].(map[string]any), where+"."+k); err != nil {
				return err
			}
		}
	case "array":
		a, err := strictjson.Array(v, where, 0, integer(s, "maxItems"))
		if err != nil {
			return err
		}
		var order []string
		if ordering, ok := s["x-order"]; ok {
			order = names(ordering)
		}
		last := -1
		for _, value := range a {
			if err := schemas.check(value, s["items"].(map[string]any), where+"[]"); err != nil {
				return err
			}
			for i, k := range order {
				if value != k {
					continue
				}
				if i <= last {
					return bad("invalid_value")
				}
				last = i
			}
		}
	case "string":
		value, ok := v.(string)
		if !ok {
			return bad("wrong_type")
		}
		if allowed, ok := s["enum"]; ok {
			_, err := strictjson.Enum(value, where, names(allowed))
			return err
		}
		if pattern, ok := s["pattern"].(string); ok && !regexp.MustCompile(pattern).MatchString(value) {
			return bad("invalid_value")
		}
		if n := integer(s, "x-max-utf8-bytes"); n != 0 && (len(value) > n || len(value) < integer(s, "x-min-utf8-bytes")) {
			return bad("invalid_value")
		}
		if n := integer(s, "x-decoded-bytes"); n != 0 {
			buf, err := base64.RawURLEncoding.Strict().DecodeString(value)
			if err != nil || len(buf) != n {
				return bad("invalid_value")
			}
		}
		if s["format"] == "date-time" {
			date, err := time.Parse(time.RFC3339, value)
			if err != nil || date.Year() == 0 {
				return bad("invalid_value")
			}
		}
		if s["x-maximum-decimal"] != nil {
			if _, err := strconv.ParseUint(value, 10, 64); err != nil {
				return bad("invalid_value")
			}
		}
	case "boolean":
		if _, ok := v.(bool); !ok {
			return bad("wrong_type")
		}
	default:
		return bad("unsupported_schema")
	}
	return nil
}

func TestV2JSONGoldens(t *testing.T) {
	schemas := schemasV2(t)
	var vectors []struct{ Name, Schema, JSON, Error string }
	v2Fixtures(t, "json", &vectors)
	for _, v := range vectors {
		t.Run(v.Name, func(t *testing.T) {
			_, err := schemas.validate(v.JSON, v.Schema, 16384)
			if got := strictjson.Rule(err); got != v.Error {
				t.Fatalf("got %q (%v), want %q", got, err, v.Error)
			}
		})
	}
}

func TestV2RouteAndSchemaBindings(t *testing.T) {
	api := load(t, "openapi-v2.json")
	if api["openapi"] != "3.1.0" || obj(t, api["info"], "info")["version"] != "2.0.0" {
		t.Fatal("incorrect V2 identity")
	}
	paths := obj(t, api["paths"], "paths")
	want := map[string][]string{
		"/v2/device/challenges": {"post"}, "/v2/sessions/discord": {"post"}, refreshPath: {"post"}, "/v2/me": {"get"},
		callbackPath: {"get"}, startPath: {"get", "post"}, confirmPath: {"post"},
		"/v2/sessions/current": {"delete"}, "/v2/admin/accounts/{discordId}/devices": {"get"},
		"/v2/admin/accounts/{discordId}/devices/hwid-reset": {"post"},
		"/v2/admin/accounts/{discordId}/devices/revoke":     {"post"}, "/v2/admin/accounts/{discordId}/disable": {"post"},
	}
	if len(paths) != len(want) {
		t.Fatal("incorrect V2 route count")
	}
	responses := obj(t, obj(t, api["components"], "components")["responses"], "responses")
	for path, methods := range want {
		p := obj(t, paths[path], path)
		if len(p) != len(methods) {
			t.Errorf("%s: unexpected method count", path)
		}
		for _, method := range methods {
			op := obj(t, p[method], method)
			security := op["security"].([]any)
			browser := browserRoute(path)
			public := browser || path == "/v2/device/challenges" || path == "/v2/sessions/discord" || path == refreshPath
			if public != (len(security) == 0) {
				t.Errorf("%s: unexpected security %v", path, security)
			}
			if !public && (len(security) != 1 || obj(t, security[0], "security")["BearerAuth"] == nil) {
				t.Errorf("%s lacks bearer security", path)
			}
			if strings.HasPrefix(path, "/v2/admin/") && op["x-motchi-required-role"] != "admin" {
				t.Errorf("%s lacks the admin grant", path)
			}
			rs := obj(t, op["responses"], "responses")
			for _, status := range []string{"400", "404", "405", "413", "415", "429", "431", "500", "503"} {
				name := refName(rs[status])
				if name == "" {
					t.Fatalf("%s %s lacks %s", method, path, status)
				}
				response := obj(t, responses[name], status)
				if browser && refName(obj(t, response["headers"], "browser error headers")["Referrer-Policy"]) != "NoReferrer" {
					t.Errorf("%s %s lacks browser referrer policy", path, status)
				}
			}
			if !public && refName(rs["401"]) != "Unauthenticated" {
				t.Errorf("%s lacks protected 401", path)
			}
			if !browser && public && path != "/v2/device/challenges" && refName(rs["401"]) != "AuthenticationFailed" {
				t.Errorf("%s lacks exchange 401", path)
			}
		}
	}
	retained := obj(t, api["x-motchi-retained-paths"], "retained")
	if len(retained) != 2 || retained["/v1/releases/metadata/{resource}"] != "openapi-v1.json" || retained["/v1/releases/targets/{target}"] != "openapi-v1.json" {
		t.Fatal("incorrect retained release routes")
	}
	isolation := obj(t, api["x-motchi-version-isolation"], "credential isolation")
	wantIsolation := map[string]any{
		"retained_v1_release_auth": "v2_only", "retained_v1_release_wire": "v1",
		"v1_sessions": "fixture_listener_only", "credential_fallback": false,
	}
	if !reflect.DeepEqual(isolation, wantIsolation) {
		t.Fatal("fixture credential or retained V1 wire isolation changed")
	}
	errorSchema := load(t, "error-v2.schema.json")
	delete(errorSchema, "$schema")
	delete(errorSchema, "title")
	if !reflect.DeepEqual(errorSchema, schemasV2(t)["Error"]) {
		t.Fatal("standalone error schema differs from OpenAPI")
	}
}

func TestV2CallbackSchema(t *testing.T) {
	api := load(t, "openapi-v2.json")
	paths := obj(t, api["paths"], "paths")
	poll := obj(t, obj(t, paths["/v2/sessions/discord"], "discord")["post"], "poll")
	pending := obj(t, obj(t, poll["responses"], "poll responses")["202"], "pending")
	browser := obj(t, obj(t, paths[callbackPath], "callback")["get"], "callback GET")
	if browser["x-motchi-log-query"] != false ||
		!reflect.DeepEqual(browser["x-motchi-query-sets"], []any{[]any{}, []any{"code", "state", "iss"}, []any{"error", "state", "iss"}}) {
		t.Fatal("callback query alternatives or redaction changed")
	}
	callbackResponses := obj(t, browser["responses"], "callback responses")
	redirect := obj(t, callbackResponses["303"], "callback redirect")
	page := obj(t, callbackResponses["200"], "completion page")
	start := obj(t, paths[startPath], "start")
	startGet := obj(t, start["get"], "start GET")
	startPage := obj(t, obj(t, startGet["responses"], "start GET responses")["200"], "start page")
	startPost := obj(t, start["post"], "start POST")
	startRedirect := obj(t, obj(t, startPost["responses"], "start POST responses")["303"], "start redirect")
	confirm := obj(t, obj(t, paths[confirmPath], "confirm")["post"], "confirm POST")
	confirmed := obj(t, obj(t, confirm["responses"], "confirm responses")["204"], "confirmed")
	if pending["content"] != nil || redirect["content"] != nil ||
		obj(t, page["content"], "completion content")["text/html; charset=utf-8"] == nil {
		t.Fatal("unexpected content on callback or poll response")
	}
	components := obj(t, api["components"], "components")
	headers := obj(t, components["headers"], "header definitions")
	for _, check := range []struct {
		response     map[string]any
		header, want string
	}{{pending, "Retry-After", "10"}, {redirect, "Location", callbackPath},
		{redirect, "Referrer-Policy", "no-referrer"}, {startRedirect, "Referrer-Policy", "no-referrer"},
		{confirmed, "Referrer-Policy", "no-referrer"},
		{page, "Referrer-Policy", "same-origin"}, {page, "Content-Security-Policy", confirmCSP},
		{startPage, "Referrer-Policy", "same-origin"}, {startPage, "Content-Security-Policy", startCSP}} {
		ref := refName(obj(t, check.response["headers"], "response headers")[check.header])
		h := obj(t, headers[ref], check.header)
		if h["required"] != true || obj(t, h["schema"], "header schema")["const"] != check.want {
			t.Errorf("%s must be %q", check.header, check.want)
		}
	}

	parameters := map[string]map[string]any{}
	for _, p := range browser["parameters"].([]any) {
		param := obj(t, p, "callback parameter")
		if param["in"] == "cookie" && param["name"] == "__Host-motchi-discord" && param["required"] == false {
			parameters["binding"] = obj(t, param["schema"], "cookie schema")
			continue
		}
		if param["in"] != "query" || param["required"] != false {
			t.Fatal("callback parameters must support the query-free page")
		}
		parameters[param["name"].(string)] = obj(t, param["schema"], "parameter schema")
	}
	if len(parameters) != 5 || integer(parameters["binding"], "x-decoded-bytes") != 32 || integer(parameters["code"], "x-max-utf8-bytes") != 2048 ||
		integer(parameters["state"], "x-decoded-bytes") != 32 || parameters["iss"]["const"] != "https://discord.com" ||
		parameters["error"]["const"] != "access_denied" {
		t.Fatal("callback parameter contract changed")
	}
}

func TestV2BrowserFormsSchema(t *testing.T) {
	api := load(t, "openapi-v2.json")
	paths := obj(t, api["paths"], "paths")
	for _, check := range []struct {
		path, status, cookie string
		parameterCount       int
	}{{startPath, "303", "BrowserBindingCookie", 1}, {confirmPath, "204", "ClearBrowserBindingCookie", 2}} {
		op := obj(t, obj(t, paths[check.path], check.path)["post"], "POST")
		body := obj(t, op["requestBody"], "form body")
		form := obj(t, obj(t, body["content"], "content")[formMime], "form")
		schema := obj(t, form["schema"], "schema")
		if check.path == confirmPath {
			variants := schema["oneOf"].([]any)
			if len(variants) != 3 {
				t.Fatal("confirmation requires three distinct form alternatives")
			}
			for i, action := range []string{"approve", "reject"} {
				decision := obj(t, variants[i+1], action)
				fields := obj(t, decision["properties"], "decision fields")
				if decision["additionalProperties"] != false || len(fields) != 2 ||
					!reflect.DeepEqual(names(decision["required"]), []string{"claimToken", action}) ||
					refName(fields["claimToken"]) != "DiscordClaimToken" || refName(fields[action]) != "DiscordId" {
					t.Fatalf("%s must submit exactly one claim token and canonical Discord ID", action)
				}
			}
			components := obj(t, api["components"], "components")
			token := obj(t, obj(t, components["schemas"], "schemas")["DiscordClaimToken"], "claim token")
			if token["type"] != "string" || token["pattern"] != "^[A-Za-z0-9_-]{43}$" || integer(token, "x-decoded-bytes") != 32 {
				t.Fatal("claim token must be 32 bytes in canonical unpadded base64url")
			}
			schema = obj(t, variants[0], "local code")
		}
		code := obj(t, obj(t, schema["properties"], "form fields")["code"], "code")
		if body["required"] != true || schema["additionalProperties"] != false ||
			!reflect.DeepEqual(names(schema["required"]), []string{"code"}) || code["pattern"] != "^[0-9ABCDEFGHJKMNPQRSTVWXYZ]{12}$" {
			t.Fatalf("%s form does not require one canonical code", check.path)
		}
		params := op["parameters"].([]any)
		if len(params) != check.parameterCount {
			t.Fatalf("%s has %d parameters, want %d", check.path, len(params), check.parameterCount)
		}
		origin := obj(t, params[0], "origin")
		if origin["name"] != "Origin" || origin["in"] != "header" || origin["required"] != true {
			t.Fatalf("%s lacks required Origin", check.path)
		}
		if check.path == confirmPath {
			binding := obj(t, params[1], "binding")
			if binding["in"] != "cookie" || binding["name"] != "__Host-motchi-discord" || binding["required"] != true {
				t.Fatal("confirmation lacks required browser binding")
			}
		}
		response := obj(t, obj(t, op["responses"], "responses")[check.status], "response")
		if response["content"] != nil || refName(obj(t, response["headers"], "headers")["Set-Cookie"]) != check.cookie {
			t.Fatalf("%s must return an empty response with the expected cookie header", check.path)
		}
	}
}
