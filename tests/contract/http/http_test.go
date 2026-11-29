// Package http_test checks the service HTTP v1 contract (contracts/http): route set, security, required
// headers, error mapping and the error body corpus.
package http_test

import (
	"encoding/json"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var dir = filepath.Join("..", "..", "..", "contracts", "http")

func load(t *testing.T, name string) map[string]any {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(dir, name))
	if err != nil {
		t.Fatal(err)
	}
	v, err := strictjson.Parse(raw, 1<<20, 32)
	if err != nil {
		t.Fatalf("%s: %v", name, err)
	}
	return v.(map[string]any)
}

func obj(t *testing.T, v any, path string) map[string]any {
	t.Helper()
	m, ok := v.(map[string]any)
	if !ok {
		t.Fatalf("%s is not an object", path)
	}
	return m
}

func errorCodes(t *testing.T) []string {
	schema := load(t, "error-v1.schema.json")
	props := obj(t, schema["properties"], "properties")
	var codes []string
	for _, c := range obj(t, props["error"], "error")["enum"].([]any) {
		codes = append(codes, c.(string))
	}
	return codes
}

var requestIDRE = regexp.MustCompile(`^[0-9a-f]{32}$`)

// validateError is the reference validator for an error body.
func validateError(codes []string) func([]byte) error {
	return func(raw []byte) error {
		v, err := strictjson.Parse(raw, 1024, 4)
		if err != nil {
			return err
		}
		m, err := strictjson.Object(v, "error", []string{"error", "requestId"})
		if err != nil {
			return err
		}
		if _, err := strictjson.Enum(m["error"], "error.error", codes); err != nil {
			return err
		}
		_, err = strictjson.String(m["requestId"], "error.requestId", requestIDRE, 32)
		return err
	}
}

func TestErrorCorpus(t *testing.T) {
	strictjson.RunCorpus(t, filepath.Join(dir, "fixtures", "errors"), validateError(errorCodes(t)))
}

func TestOpenAPIRouteSet(t *testing.T) {
	api := load(t, "openapi-v1.json")
	if api["openapi"] != "3.1.0" {
		t.Fatalf("openapi version %v", api["openapi"])
	}
	if obj(t, api["info"], "info")["version"] != "1.0.0" {
		t.Fatalf("contract version changed without review")
	}
	want := []string{
		"DELETE /v1/sessions/current", "GET /v1/me", "GET /v1/releases/metadata/{resource}",
		"GET /v1/releases/targets/{target}", "POST /v1/sessions",
	}
	var got []string
	for path, item := range obj(t, api["paths"], "paths") {
		for method := range obj(t, item, path) {
			got = append(got, strings.ToUpper(method)+" "+path)
		}
	}
	sort.Strings(got)
	if strings.Join(got, "|") != strings.Join(want, "|") {
		t.Fatalf("route set\n got  %v\n want %v", got, want)
	}
	internal := obj(t, api["x-motchi-internal-paths"], "x-motchi-internal-paths")
	if len(internal) != 2 || internal["/livez"] == nil || internal["/readyz"] == nil {
		t.Fatalf("internal paths must be exactly /livez and /readyz")
	}
}

func TestOpenAPIOperations(t *testing.T) {
	api := load(t, "openapi-v1.json")
	comps := obj(t, api["components"], "components")
	responses := obj(t, comps["responses"], "responses")
	codes := map[string]bool{}
	for _, c := range errorCodes(t) {
		codes[c] = true
	}
	statusOf := map[string]string{
		"InvalidRequest": "400", "InvalidCredentials": "401", "Unauthenticated": "401", "Forbidden": "403",
		"NotFound": "404", "RequestTooLarge": "413", "UnsupportedMediaType": "415", "RateLimited": "429",
		"HeadersTooLarge": "431", "InternalError": "500", "NotReady": "503",
	}
	common := []string{"X-Request-ID", "Cache-Control", "X-Content-Type-Options"}
	checkHeaders := func(where string, r map[string]any, extra ...string) {
		h := obj(t, r["headers"], where+".headers")
		for _, name := range append(common, extra...) {
			if h[name] == nil {
				t.Errorf("%s lacks header %s", where, name)
			}
		}
	}
	for name, r := range responses {
		rm := obj(t, r, name)
		code, _ := rm["x-error"].(string)
		if !codes[code] {
			t.Errorf("response %s maps to unknown error %q", name, code)
		}
		var extra []string
		switch name {
		case "Unauthenticated":
			extra = []string{"WWW-Authenticate"}
		case "RateLimited", "NotReady":
			extra = []string{"Retry-After"}
		}
		checkHeaders("responses."+name, rm, extra...)
		schema := obj(t, obj(t, obj(t, rm["content"], name)["application/json"], name)["schema"], name)
		if schema["$ref"] != "#/components/schemas/Error" {
			t.Errorf("response %s does not use the Error schema", name)
		}
	}
	for path, item := range obj(t, api["paths"], "paths") {
		for method, op := range obj(t, item, path) {
			where := strings.ToUpper(method) + " " + path
			om := obj(t, op, where)
			if _, ok := om["operationId"].(string); !ok {
				t.Errorf("%s lacks operationId", where)
			}
			protected := path != "/v1/sessions"
			_, hasSecurity := om["security"]
			if protected != hasSecurity {
				t.Errorf("%s: protected=%v but security present=%v", where, protected, hasSecurity)
			}
			rs := obj(t, om["responses"], where+".responses")
			for _, s := range []string{"400", "429", "431", "500", "503"} {
				if rs[s] == nil {
					t.Errorf("%s lacks %s", where, s)
				}
			}
			if protected && rs["401"] == nil {
				t.Errorf("%s lacks 401", where)
			}
			for status, r := range rs {
				rm := obj(t, r, where+" "+status)
				if ref, ok := rm["$ref"].(string); ok {
					name := strings.TrimPrefix(ref, "#/components/responses/")
					if statusOf[name] != status {
						t.Errorf("%s %s references %s (status %s)", where, status, name, statusOf[name])
					}
					continue
				}
				if !strings.HasPrefix(status, "2") {
					t.Errorf("%s %s: non-success responses must reference a shared error response", where, status)
				}
				checkHeaders(where+" "+status, rm)
			}
		}
	}
	limits := obj(t, api["x-motchi-limits"], "limits")
	for k, want := range map[string]int64{"request_header_bytes": 16384, "error_body_bytes": 1024, "json_max_depth": 12,
		"session_request_bytes": 16384, "target_response_bytes": 134217728} {
		n, err := limits[k].(json.Number).Int64()
		if err != nil || n != want {
			t.Errorf("limit %s = %v, want %d", k, limits[k], want)
		}
	}
}

func TestPathPatterns(t *testing.T) {
	api := load(t, "openapi-v1.json")
	params := obj(t, obj(t, api["components"], "components")["parameters"], "parameters")
	pattern := func(name string) *regexp.Regexp {
		s := obj(t, obj(t, params[name], name)["schema"], name)
		return regexp.MustCompile(s["pattern"].(string))
	}
	meta, target := pattern("MetadataResource"), pattern("TargetName")
	for _, ok := range []string{"timestamp.json", "1.root.json", "42.snapshot.json", "7.dev.json"} {
		if !meta.MatchString(ok) {
			t.Errorf("metadata %q rejected", ok)
		}
	}
	for _, bad := range []string{"0.root.json", "root.json", "1.ROOT.json", "../1.root.json", "1.root.json?x", "1.root.json%2f", "1.other.json"} {
		if meta.MatchString(bad) {
			t.Errorf("metadata %q accepted", bad)
		}
	}
	digest := strings.Repeat("ab", 32)
	if !target.MatchString(digest + ".motchi-standalone-windows-x64.exe") {
		t.Errorf("target name rejected")
	}
	for _, bad := range []string{digest, strings.ToUpper(digest) + ".x", digest + "./x", digest + "..", "x." + digest, digest + ".a/b"} {
		if target.MatchString(bad) {
			t.Errorf("target %q accepted", bad)
		}
	}
}
