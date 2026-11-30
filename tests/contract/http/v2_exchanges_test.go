package http_test

import (
	"encoding/json"
	"strconv"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

type exchangeV2 struct {
	Name, Method, Path, Request, Body, Error string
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
	if strings.HasPrefix(v.Path, "/v1/") {
		spec = legacy
	}
	if v.Status >= 300 && v.Status < 400 {
		if v.Startup != 504 {
			return "mapping"
		}
		return "redirect_refused"
	}
	op := obj(t, obj(t, obj(t, spec["paths"], "paths")[v.Path], v.Path)[strings.ToLower(v.Method)], v.Method)
	r := obj(t, obj(t, op["responses"], "responses")[strconv.Itoa(v.Status)], "status")
	if v.Status >= 400 {
		r = obj(t, obj(t, obj(t, spec["components"], "components")["responses"], "responses")[refName(r)], "error response")
	}
	h := v.Headers
	common := requestIDRE.MatchString(h["X-Request-ID"]) && h["Cache-Control"] == "no-store" && h["X-Content-Type-Options"] == "nosniff"
	if !common {
		return "headers"
	}
	retry := h["Retry-After"]
	if v.Status == 429 || v.Status == 503 {
		n, err := strconv.Atoi(retry)
		if err != nil || n < 1 || n > 3600 || strconv.Itoa(n) != retry {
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
	if v.Status == 405 && h["Allow"] != v.Method {
		return "headers"
	}

	if v.Status >= 400 {
		if v.ArtifactBytes != 0 {
			return "artifact_leak"
		}
		if h["Content-Type"] != "application/json" {
			return "headers"
		}
		parsed, err := schemas.validate(v.Body, "Error", 1024)
		if err != nil {
			return strictjson.Rule(err)
		}
		body := obj(t, parsed, "body")
		if body["requestId"] != h["X-Request-ID"] {
			return "request_id"
		}
		mapping := map[string]int{"authentication_failed": 301, "unauthenticated": 302, "forbidden": 401, "rate_limited": 601, "not_ready": 602}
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

func TestV2ExchangesGoldens(t *testing.T) {
	api, legacy, schemas := load(t, "openapi-v2.json"), load(t, "openapi-v1.json"), schemasV2(t)
	var fixtures []exchangeV2
	v2Fixtures(t, "exchanges", &fixtures)
	for _, f := range fixtures {
		t.Run(f.Name, func(t *testing.T) {
			if got := checkExchange(t, f, api, legacy, schemas); got != f.Error {
				t.Fatalf("got %q, want %q", got, f.Error)
			}
		})
	}
}

type ingressV2 struct {
	Name, Expected                                                       string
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
	if r.Line > integer(limits, "request_line_bytes") || r.HeaderBytes > integer(limits, "request_header_bytes") ||
		r.FieldCount > integer(limits, "request_header_count") {
		return "431"
	}
	if r.Hosts != 1 || r.AuthFields > 1 || r.CombinedAuth || r.AmbiguousFraming || r.Range || r.Version == 2 && r.InvalidPseudo {
		return "400"
	}
	if !strings.HasPrefix(r.Target, "/") || strings.ContainsAny(r.Target, "%?\\#") {
		return "400"
	}
	for _, c := range r.Target {
		if c < 0x21 || c > 0x7e {
			return "400"
		}
	}
	for _, part := range strings.Split(r.Target[1:], "/") {
		if part == "" || part == "." || part == ".." {
			return "400"
		}
	}
	path := r.Target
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

func TestV2IngressGoldens(t *testing.T) {
	api := load(t, "openapi-v2.json")
	rawLimits := obj(t, api["x-motchi-limits"], "limits")
	for name, want := range map[string]int{"request_line_bytes": 256, "request_header_bytes": 16384, "request_header_count": 64,
		"request_json_bytes": 16384, "response_json_bytes": 4096, "error_body_bytes": 1024, "json_max_depth": 12} {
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
