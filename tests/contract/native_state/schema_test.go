package native_state

import (
	"encoding/json"
	"fmt"
	"math/big"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

// This deliberately small evaluator supports only the keywords present in the
// persisted-state schema. Unknown keywords fail the test instead of being ignored.
var schemaKeywords = map[string]bool{
	"$schema": true, "$id": true, "$ref": true, "$defs": true, "title": true,
	"description": true, "type": true, "const": true, "enum": true, "allOf": true,
	"additionalProperties": true, "required": true, "properties": true, "maxProperties": true,
	"propertyNames": true, "minimum": true, "maximum": true, "maxLength": true,
	"pattern": true, "format": true,
}

func schemaFile(t *testing.T) map[string]any {
	t.Helper()
	p := filepath.Join("..", "..", "..", "contracts", "artifact", "standalone-qa-trust-state-v1.schema.json")
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	v, err := strictjson.Parse(b, 1<<20, 32)
	if err != nil {
		t.Fatal(err)
	}
	s := v.(map[string]any)
	if err := checkSchemaKeywords(s); err != nil {
		t.Fatal(err)
	}
	return s
}

func checkSchemaKeywords(v any) error {
	x, ok := v.(map[string]any)
	if !ok {
		return nil
	}
	for k := range x {
		if !schemaKeywords[k] {
			return fmt.Errorf("unsupported schema keyword %q", k)
		}
	}
	for _, key := range []string{"$defs", "properties"} {
		if m, ok := x[key].(map[string]any); ok {
			for _, child := range m {
				if err := checkSchemaKeywords(child); err != nil {
					return err
				}
			}
		}
	}
	if a, ok := x["allOf"].([]any); ok {
		for _, child := range a {
			if err := checkSchemaKeywords(child); err != nil {
				return err
			}
		}
	}
	if m, ok := x["additionalProperties"].(map[string]any); ok {
		if err := checkSchemaKeywords(m); err != nil {
			return err
		}
	}
	if m, ok := x["propertyNames"].(map[string]any); ok {
		if err := checkSchemaKeywords(m); err != nil {
			return err
		}
	}
	return nil
}

func schemaValidate(s map[string]any, v any) error { return schemaAt(s, s, v) }

func schemaAt(root, s map[string]any, v any) error {
	if ref, ok := s["$ref"].(string); ok {
		if !strings.HasPrefix(ref, "#/$defs/") {
			return fmt.Errorf("unsupported ref %q", ref)
		}
		defs := root["$defs"].(map[string]any)
		d, ok := defs[strings.TrimPrefix(ref, "#/$defs/")].(map[string]any)
		if !ok {
			return fmt.Errorf("unresolved ref %q", ref)
		}
		if err := schemaAt(root, d, v); err != nil {
			return err
		}
	}
	if a, ok := s["allOf"].([]any); ok {
		for _, item := range a {
			if err := schemaAt(root, item.(map[string]any), v); err != nil {
				return err
			}
		}
	}
	if typ, ok := s["type"].(string); ok && !schemaType(v, typ) {
		return fmt.Errorf("type %s", typ)
	}
	if c, ok := s["const"]; ok && !schemaEqual(v, c) {
		return fmt.Errorf("const")
	}
	if es, ok := s["enum"].([]any); ok {
		found := false
		for _, e := range es {
			found = found || schemaEqual(v, e)
		}
		if !found {
			return fmt.Errorf("enum")
		}
	}
	if n, ok := v.(json.Number); ok {
		i, ok := exactBigInt(n)
		if !ok {
			return fmt.Errorf("exact integer")
		}
		if bound, yes := s["minimum"]; yes {
			minimum, ok := exactBigInt(bound.(json.Number))
			if !ok || i.Cmp(minimum) < 0 {
				return fmt.Errorf("minimum")
			}
		}
		if bound, yes := s["maximum"]; yes {
			maximum, ok := exactBigInt(bound.(json.Number))
			if !ok || i.Cmp(maximum) > 0 {
				return fmt.Errorf("maximum")
			}
		}
	}
	if str, ok := v.(string); ok {
		if n, yes := s["maxLength"]; yes && len([]rune(str)) > int(exactInt(n)) {
			return fmt.Errorf("maxLength")
		}
		if p, yes := s["pattern"].(string); yes {
			re, err := regexp.Compile(p)
			if err != nil {
				return fmt.Errorf("non-RE2 pattern %q: %w", p, err)
			}
			if !re.MatchString(str) {
				return fmt.Errorf("pattern")
			}
		}
		if f, yes := s["format"]; yes && f == "date-time" {
			if _, err := time.Parse("2006-01-02T15:04:05Z", str); err != nil {
				return fmt.Errorf("format")
			}
		}
	}
	if m, ok := v.(map[string]any); ok {
		if n, yes := s["maxProperties"]; yes && int64(len(m)) > exactInt(n) {
			return fmt.Errorf("maxProperties")
		}
		if req, yes := s["required"].([]any); yes {
			for _, key := range req {
				if _, exists := m[key.(string)]; !exists {
					return fmt.Errorf("required %s", key)
				}
			}
		}
		props, _ := s["properties"].(map[string]any)
		if pn, yes := s["propertyNames"].(map[string]any); yes {
			for key := range m {
				if err := schemaAt(root, pn, key); err != nil {
					return fmt.Errorf("propertyNames: %w", err)
				}
			}
		}
		for key, value := range m {
			if ps, exists := props[key].(map[string]any); exists {
				if err := schemaAt(root, ps, value); err != nil {
					return fmt.Errorf("%s: %w", key, err)
				}
				continue
			}
			if ap, exists := s["additionalProperties"]; exists {
				switch a := ap.(type) {
				case bool:
					if !a {
						return fmt.Errorf("additionalProperties")
					}
				case map[string]any:
					if err := schemaAt(root, a, value); err != nil {
						return fmt.Errorf("additionalProperties: %w", err)
					}
				}
			}
		}
	}
	return nil
}

func exactInt(v any) int64 { n, _ := v.(json.Number); i, _ := n.Int64(); return i }
func schemaType(v any, typ string) bool {
	switch typ {
	case "object":
		_, ok := v.(map[string]any)
		return ok
	case "string":
		_, ok := v.(string)
		return ok
	case "integer":
		n, ok := v.(json.Number)
		if !ok {
			return false
		}
		_, ok = exactBigInt(n)
		return ok
	}
	return false
}

func exactBigInt(n json.Number) (*big.Int, bool) {
	if strings.ContainsAny(n.String(), ".eE+") {
		return nil, false
	}
	i, ok := new(big.Int).SetString(n.String(), 10)
	return i, ok
}

// schemaEqual compares JSON values without coercing types: "1" is not 1.
func schemaEqual(a, b any) bool {
	return reflect.TypeOf(a) == reflect.TypeOf(b) && fmt.Sprint(a) == fmt.Sprint(b)
}

func TestStateSchemaCorpusAndMutationSensitivity(t *testing.T) {
	s := schemaFile(t)
	if err := pinSchemaContract(s); err != nil {
		t.Fatal(err)
	}
	base := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "valid")
	for _, name := range []string{"minimal.json", "populated.json"} {
		raw, err := os.ReadFile(filepath.Join(base, name))
		if err != nil {
			t.Fatal(err)
		}
		v, err := strictjson.Parse(raw, maxRecord, 8)
		if err != nil {
			t.Fatal(err)
		}
		if err := schemaValidate(s, v); err != nil {
			t.Errorf("schema rejected %s: %v", name, err)
		}
		if name == "populated.json" {
			paths := requiredPaths(s, s, v, nil)
			for _, path := range paths {
				probe := cloneValue(t, v)
				deleteAtPath(t, probe, path)
				if err := schemaValidate(s, probe); err == nil {
					t.Errorf("missing required field %s accepted", strings.Join(path, "."))
				}
			}
		}
	}
	// Apply the three review mutations in memory. The contract pin must reject each.
	dropRequired := cloneSchema(t, s)
	req := dropRequired["required"].([]any)
	dropRequired["required"] = req[1:]
	widenMaximum := cloneSchema(t, s)
	widenMaximum["properties"].(map[string]any)["lastTrustedUnixNano"].(map[string]any)["maximum"] = json.Number("9223372036854775808")
	dropAdditional := cloneSchema(t, s)
	dropAdditional["additionalProperties"] = true
	for label, mutated := range map[string]map[string]any{"drop required": dropRequired, "widen maximum": widenMaximum, "drop additionalProperties false": dropAdditional} {
		if pinSchemaContract(mutated) == nil {
			t.Errorf("contract pin missed mutation: %s", label)
		}
	}
}

func requiredPaths(root, schema map[string]any, value any, path []string) [][]string {
	var out [][]string
	if ref, ok := schema["$ref"].(string); ok {
		name := strings.TrimPrefix(ref, "#/$defs/")
		out = append(out, requiredPaths(root, root["$defs"].(map[string]any)[name].(map[string]any), value, path)...)
	}
	if all, ok := schema["allOf"].([]any); ok {
		for _, sub := range all {
			out = append(out, requiredPaths(root, sub.(map[string]any), value, path)...)
		}
	}
	m, ok := value.(map[string]any)
	if !ok {
		return out
	}
	if req, ok := schema["required"].([]any); ok {
		for _, r := range req {
			out = append(out, append(append([]string{}, path...), r.(string)))
		}
	}
	props, _ := schema["properties"].(map[string]any)
	for key, child := range m {
		if sub, ok := props[key].(map[string]any); ok {
			out = append(out, requiredPaths(root, sub, child, append(append([]string{}, path...), key))...)
		} else if sub, ok := schema["additionalProperties"].(map[string]any); ok {
			out = append(out, requiredPaths(root, sub, child, append(append([]string{}, path...), key))...)
		}
	}
	return out
}
func deleteAtPath(t *testing.T, v any, path []string) {
	t.Helper()
	m, ok := v.(map[string]any)
	if !ok {
		t.Fatalf("not object at %v", path)
	}
	if len(path) == 1 {
		delete(m, path[0])
		return
	}
	next, ok := m[path[0]]
	if !ok {
		t.Fatalf("missing path %v", path)
	}
	deleteAtPath(t, next, path[1:])
}

func TestSchemaRegexBoundaryEquivalence(t *testing.T) {
	s := schemaFile(t)
	defs := s["$defs"].(map[string]any)
	expiryPattern := defs["applicability"].(map[string]any)["properties"].(map[string]any)["applicabilityExpiresAt"].(map[string]any)["pattern"].(string)
	yearRE := regexp.MustCompile(expiryPattern)
	for _, tc := range []struct {
		year  string
		valid bool
	}{{"0000", false}, {"0001", true}, {"0099", true}, {"0100", true}, {"0999", true}, {"1000", true}, {"9999", true}} {
		got := yearRE.MatchString(tc.year + "-01-02T03:04:05Z")
		if got != tc.valid {
			t.Errorf("year %s pattern=%v want %v", tc.year, got, tc.valid)
		}
	}
	targetPattern := defs["targetIdentity"].(map[string]any)["properties"].(map[string]any)["name"].(map[string]any)["pattern"].(string)
	nameRE := regexp.MustCompile(targetPattern)
	prefix := strings.Repeat("a", 64) + "."
	for _, tc := range []struct {
		suffix string
		valid  bool
	}{{"a", true}, {strings.Repeat("a", 96), true}, {"a.", false}, {"-x", false}, {strings.Repeat("a", 97), false}} {
		if got := nameRE.MatchString(prefix + tc.suffix); got != tc.valid {
			t.Errorf("target suffix %q pattern=%v want %v", tc.suffix, got, tc.valid)
		}
	}
}

func TestEverySchemaIntegerBoundAtLimitAndAdjacentValue(t *testing.T) {
	s := schemaFile(t)
	var integerSchemas []map[string]any
	collectIntegerSchemas(s, &integerSchemas)
	if len(integerSchemas) == 0 {
		t.Fatal("no integer schemas found")
	}
	for i, node := range integerSchemas {
		min, hasMin := node["minimum"]
		max, hasMax := node["maximum"]
		if !hasMin || !hasMax {
			t.Errorf("integer schema %d missing a bound", i)
			continue
		}
		lo, hi := new(big.Int), new(big.Int)
		if _, ok := lo.SetString(fmt.Sprint(min), 10); !ok {
			t.Fatalf("bad minimum %v", min)
		}
		if _, ok := hi.SetString(fmt.Sprint(max), 10); !ok {
			t.Fatalf("bad maximum %v", max)
		}
		for label, tc := range map[string]struct {
			n      *big.Int
			reject bool
		}{"minimum": {lo, false}, "minimum-1": {new(big.Int).Sub(new(big.Int).Set(lo), big.NewInt(1)), true}, "maximum": {hi, false}, "maximum+1": {new(big.Int).Add(new(big.Int).Set(hi), big.NewInt(1)), true}} {
			err := schemaAt(s, node, json.Number(tc.n.String()))
			if tc.reject && err == nil {
				t.Errorf("schema %d %s accepted", i, label)
			}
			if !tc.reject && err != nil {
				t.Errorf("schema %d %s rejected: %v", i, label, err)
			}
		}
	}
}
func collectIntegerSchemas(schema map[string]any, out *[]map[string]any) {
	if schema["type"] == "integer" {
		*out = append(*out, schema)
	}
	for _, key := range []string{"$defs", "properties"} {
		if m, ok := schema[key].(map[string]any); ok {
			for _, sub := range m {
				if node, ok := sub.(map[string]any); ok {
					collectIntegerSchemas(node, out)
				}
			}
		}
	}
	if a, ok := schema["allOf"].([]any); ok {
		for _, sub := range a {
			collectIntegerSchemas(sub.(map[string]any), out)
		}
	}
	if m, ok := schema["additionalProperties"].(map[string]any); ok {
		collectIntegerSchemas(m, out)
	}
}

func TestReaderRejectsMalformedAndDuplicateJSONAtDecodeStage(t *testing.T) {
	cases := []struct {
		name string
		raw  []byte
		rule string
	}{
		{"nested duplicate", []byte(`{"a":{"x":1,"x":2}}`), "duplicate_key"},
		{"unicode escaped duplicate", []byte(`{"x":1,"\u0078":2}`), "duplicate_key"},
		{"malformed UTF-8", []byte{0xff}, "invalid_utf8"},
		{"malformed JSON", []byte(`{"a":]`), "syntax"},
		{"truncated JSON", []byte(`{"a":`), "syntax"},
		{"trailing data", []byte(`{} {}`), "trailing_data"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := strictjson.Parse(tc.raw, maxRecord, 8)
			if err == nil || strictjson.Rule(err) != tc.rule {
				t.Fatalf("strict reader error=%v want %s", err, tc.rule)
			}
			// Run the record model on these bytes; this still does not exercise a store.
			root := transitionIdentity{Version: 1, SHA256: strings.Repeat("a", 64), Length: 1}
			outcome := runRecordModel(tc.raw, testClockBounds(), recordBinding{environment: "test", currentRoot: root})
			if outcome == nil || outcome.category != categoryStateCorrupt || outcome.stage != stageDecodeValidate {
				t.Fatalf("record model outcome = %+v, want %s at %s", outcome, categoryStateCorrupt, stageDecodeValidate)
			}
		})
	}
}

func pinSchemaContract(s map[string]any) error {
	req := s["required"].([]any)
	required := map[string]bool{}
	for _, v := range req {
		required[fmt.Sprint(v)] = true
	}
	for _, k := range []string{"schema", "environment", "root", "lastTrustedUnixNano", "accepted", "applicability"} {
		if !required[k] {
			return fmt.Errorf("required field %s absent", k)
		}
	}
	if s["additionalProperties"] != false {
		return fmt.Errorf("top-level additionalProperties must be false")
	}
	props := s["properties"].(map[string]any)
	n := props["lastTrustedUnixNano"].(map[string]any)["maximum"]
	if fmt.Sprint(n) != "9223372036854775807" {
		return fmt.Errorf("lastTrustedUnixNano maximum drifted: %v", n)
	}
	return nil
}

func cloneSchema(t *testing.T, s map[string]any) map[string]any {
	t.Helper()
	b, _ := json.Marshal(s)
	var out map[string]any
	d := json.NewDecoder(strings.NewReader(string(b)))
	d.UseNumber()
	if err := d.Decode(&out); err != nil {
		t.Fatal(err)
	}
	return out
}
func cloneValue(t *testing.T, v any) any {
	t.Helper()
	b, _ := json.Marshal(v)
	var out any
	d := json.NewDecoder(strings.NewReader(string(b)))
	d.UseNumber()
	if err := d.Decode(&out); err != nil {
		t.Fatal(err)
	}
	return out
}
