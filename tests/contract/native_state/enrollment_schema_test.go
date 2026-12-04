package native_state

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

const maxEnrollmentMarker = 512
const enrollmentSchemaConstraintsSHA256 = "9201273cad1b7c9733ae5949ce40acf5a73447d44d60722f6c2e2e5d0363d7cf"

type enrollmentFailure struct {
	Category string
	Stage    string
	Reason   string
}

const (
	enrollmentReasonSize      = "size"
	enrollmentReasonParse     = "parse/duplicate"
	enrollmentReasonCanonical = "canonical"
	enrollmentReasonSchema    = "schema"
)

func readEnrollmentSchema() (map[string]any, error) {
	path := filepath.Join("..", "..", "..", "contracts", "artifact", "standalone-qa-trust-state-v1.enrollment.schema.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	value, err := strictjson.Parse(raw, 1<<20, 32)
	if err != nil {
		return nil, err
	}
	schema, ok := value.(map[string]any)
	if !ok {
		return nil, fmt.Errorf("enrollment schema root is not an object")
	}
	if err := checkSchemaKeywords(schema); err != nil {
		return nil, err
	}
	return schema, nil
}

func decodeEnrollmentMarker(raw []byte, schema map[string]any) (map[string]any, enrollmentFailure) {
	invalid := func(reason string) enrollmentFailure {
		return enrollmentFailure{Category: "STATE_CORRUPT", Stage: "SECURE_OPEN_READ_DECODE_VALIDATE", Reason: reason}
	}
	if len(raw) > maxEnrollmentMarker {
		return nil, invalid(enrollmentReasonSize)
	}
	value, err := strictjson.Parse(raw, maxEnrollmentMarker, 8)
	if err != nil {
		return nil, invalid(enrollmentReasonParse)
	}
	canonical, err := canonicalJSON(value)
	if err != nil || string(canonical) != string(raw) {
		return nil, invalid(enrollmentReasonCanonical)
	}
	if err := schemaValidate(schema, value); err != nil {
		return nil, invalid(enrollmentReasonSchema)
	}
	marker, ok := value.(map[string]any)
	if !ok {
		return nil, invalid(enrollmentReasonSchema)
	}
	return marker, enrollmentFailure{}
}

// checkEnrollmentLoad exercises the byte decoder and ordered caller binding (Δ).
func checkEnrollmentLoad(markerBytes, recordBytes []byte, requestEnvironment string, source trustedRootSource) enrollmentFailure {
	return checkEnrollmentOperation(markerBytes, recordBytes, requestEnvironment, source, "", transitionIdentity{})
}

func checkEnrollmentOperation(markerBytes, recordBytes []byte, requestEnvironment string, source trustedRootSource, operation string, operationRoot transitionIdentity) enrollmentFailure {
	schema, err := readEnrollmentSchema()
	if err != nil {
		return enrollmentFailure{Category: "STATE_CORRUPT", Stage: "SECURE_OPEN_READ_DECODE_VALIDATE"}
	}
	marker, failure := decodeEnrollmentMarker(markerBytes, schema)
	if failure.Category != "" {
		return failure
	}
	return checkEnrollmentLoadDecoded(marker, recordBytes, requestEnvironment, source, operation, operationRoot)
}

func checkEnrollmentLoadDecoded(marker map[string]any, recordBytes []byte, requestEnvironment string, source trustedRootSource, operation string, operationRoot transitionIdentity) enrollmentFailure {
	binding := enrollmentFailure{Category: "STATE_BINDING", Stage: "OPERATION_BINDING"}
	if err := validate(recordBytes, testClockBounds()); err != nil {
		return enrollmentFailure{Category: "STATE_CORRUPT", Stage: "SECURE_OPEN_READ_DECODE_VALIDATE", Reason: enrollmentReasonSchema}
	}
	var record transitionState
	if err := json.Unmarshal(recordBytes, &record); err != nil {
		return enrollmentFailure{Category: "STATE_CORRUPT", Stage: "SECURE_OPEN_READ_DECODE_VALIDATE", Reason: enrollmentReasonParse}
	}
	initialRoot, ok := marker["initialRoot"].(map[string]any)
	if !ok || source.InitialRoot != identityFromJSON(initialRoot) || !source.InputPresent {
		return binding
	}
	if marker["environment"] != requestEnvironment || record.Environment != requestEnvironment {
		return binding
	}
	if !trustedCurrentRootSource(source) || !recordRootOperationAllowed(record.Root, source, operation, operationRoot) {
		return binding
	}
	return enrollmentFailure{}
}

func recordRootOperationAllowed(recordRoot transitionIdentity, source trustedRootSource, operation string, operationRoot transitionIdentity) bool {
	chain := source.Chain
	if len(chain) == 0 && source.InitialRoot == source.CurrentRoot {
		chain = []transitionIdentity{source.InitialRoot}
	}
	for i, root := range chain {
		if root != recordRoot {
			continue
		}
		if i == len(chain)-1 {
			return true
		}
		return operation == "RotateRoot" && operationRoot == chain[i+1]
	}
	return false
}

func identityFromJSON(value map[string]any) transitionIdentity {
	version, _ := value["version"].(json.Number)
	length, _ := value["length"].(json.Number)
	v, _ := version.Int64()
	l, _ := length.Int64()
	digest, _ := value["sha256"].(string)
	return transitionIdentity{Version: v, SHA256: digest, Length: l}
}

func TestEnrollmentSchemaPinAndCorpus(t *testing.T) {
	schema, err := readEnrollmentSchema()
	if err != nil {
		t.Fatal(err)
	}
	canonical, err := json.Marshal(withoutDescriptions(schema))
	if err != nil {
		t.Fatal(err)
	}
	digest := sha256.Sum256(canonical)
	if got := hex.EncodeToString(digest[:]); got != enrollmentSchemaConstraintsSHA256 {
		t.Fatalf("enrollment schema constraints digest = %s; review and pin", got)
	}
	base := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "enrollment")
	valid, err := os.ReadFile(filepath.Join(base, "valid", "marker.json"))
	if err != nil {
		t.Fatal(err)
	}
	validBytes := []byte(`{"environment":"test","initialRoot":{"length":2829,"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","version":1},"schema":1}`)
	if !bytes.Equal(valid, validBytes) {
		t.Fatalf("valid marker fixture bytes = %q, want exact canonical bytes %q", valid, validBytes)
	}
	if _, failure := decodeEnrollmentMarker(valid, schema); failure.Category != "" {
		t.Fatalf("valid marker rejected: %+v", failure)
	}
	if _, failure := decodeEnrollmentMarker(append(append([]byte(nil), valid...), '\n'), schema); failure.Category != "STATE_CORRUPT" || failure.Stage != "SECURE_OPEN_READ_DECODE_VALIDATE" || failure.Reason != enrollmentReasonCanonical {
		t.Fatalf("valid marker plus terminal LF = %+v, want canonical rejection", failure)
	}
	cases := []struct {
		name, category, stage, reason string
		mutate                        func([]byte) []byte
	}{
		{"unknown_key.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonSchema, func(b []byte) []byte {
			return bytes.Replace(b, []byte(`,"schema":1}`), []byte(`,"schema":1,"x-unknown":"x"}`), 1)
		}},
		{"duplicate_key.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonParse, func(b []byte) []byte {
			return bytes.Replace(b, []byte(`,"schema":1}`), []byte(`,"schema":1,"schema":1}`), 1)
		}},
		{"missing_field.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonSchema, func(b []byte) []byte { return bytes.Replace(b, []byte(`,"schema":1}`), []byte(`}`), 1) }},
		{"wrong_environment.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonSchema, func(b []byte) []byte {
			return bytes.Replace(b, []byte(`"environment":"test"`), []byte(`"environment":"local"`), 1)
		}},
		{"wrong_type.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonSchema, func(b []byte) []byte { return bytes.Replace(b, []byte(`"schema":1`), []byte(`"schema":"1"`), 1) }},
		{"root_length_out_of_bound.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonSchema, func(b []byte) []byte { return bytes.Replace(b, []byte(`"length":2829`), []byte(`"length":512001`), 1) }},
		{"noncanonical.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonCanonical, func(b []byte) []byte { return bytes.Replace(b, []byte(`{`), []byte(`{ `), 1) }},
		{"trailing_newline.json", "STATE_CORRUPT", "SECURE_OPEN_READ_DECODE_VALIDATE", enrollmentReasonCanonical, func(b []byte) []byte { return append(append([]byte(nil), b...), '\n') }},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			raw, err := os.ReadFile(filepath.Join(base, "invalid", tc.name))
			if err != nil {
				t.Fatal(err)
			}
			wantBytes := tc.mutate(valid)
			if !bytes.Equal(raw, wantBytes) {
				t.Fatalf("fixture differs from valid marker beyond intended mutation\n got: %q\nwant: %q", raw, wantBytes)
			}
			_, got := decodeEnrollmentMarker(raw, schema)
			if got.Category != tc.category || got.Stage != tc.stage || got.Reason != tc.reason {
				t.Fatalf("validator result = %+v, want %s at %s for %s", got, tc.category, tc.stage, tc.reason)
			}
		})
	}
	oversized, err := os.ReadFile(filepath.Join(base, "invalid", "oversized.json"))
	if err != nil {
		t.Fatal(err)
	}
	if _, got := decodeEnrollmentMarker(oversized, schema); got.Category != "STATE_CORRUPT" || got.Stage != "SECURE_OPEN_READ_DECODE_VALIDATE" || got.Reason != enrollmentReasonSize {
		t.Fatalf("oversize validator result = %+v, want size rejection", got)
	}
}

func TestEnrollmentRestartAfterRotationUsesCurrentChainRoot(t *testing.T) {
	base := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1")
	marker, err := os.ReadFile(filepath.Join(base, "enrollment", "valid", "marker.json"))
	if err != nil {
		t.Fatal(err)
	}
	record, err := os.ReadFile(filepath.Join(base, "valid", "minimal.json"))
	if err != nil {
		t.Fatal(err)
	}
	var state map[string]any
	decoder := json.NewDecoder(strings.NewReader(string(record)))
	decoder.UseNumber()
	if err := decoder.Decode(&state); err != nil {
		t.Fatal(err)
	}
	rotated := transitionIdentity{Version: 2, SHA256: strings.Repeat("b", 64), Length: 1200}
	state["root"] = map[string]any{"version": json.Number("2"), "sha256": rotated.SHA256, "length": json.Number("1200")}
	rotatedRecord, err := canonicalJSON(state)
	if err != nil {
		t.Fatal(err)
	}
	if err := validate(rotatedRecord, testClockBounds()); err != nil {
		t.Fatalf("rotated record fixture invalid: %v", err)
	}
	initial := transitionIdentity{Version: 1, SHA256: strings.Repeat("a", 64), Length: 2829}
	source := trustedRootSource{InitialRoot: initial, CurrentRoot: rotated, Chain: []transitionIdentity{initial, rotated}, Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true}
	if got := checkEnrollmentLoad(marker, rotatedRecord, "test", source); got.Category != "" {
		t.Fatalf("valid restart after rotation rejected: %+v", got)
	}
	wrong := rotated
	wrong.SHA256 = strings.Repeat("c", 64)
	state["root"] = map[string]any{"version": json.Number("2"), "sha256": wrong.SHA256, "length": json.Number("1200")}
	wrongRecord, err := canonicalJSON(state)
	if err != nil {
		t.Fatal(err)
	}
	if got := checkEnrollmentLoad(marker, wrongRecord, "test", source); got.Category != "STATE_BINDING" || got.Stage != "OPERATION_BINDING" {
		t.Fatalf("record not equal to chain result = %+v, want STATE_BINDING at OPERATION_BINDING", got)
	}
	laggingSource := trustedRootSource{InitialRoot: initial, CurrentRoot: rotated, Chain: []transitionIdentity{initial, rotated}, Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true}
	initialRecord := record
	if got := checkEnrollmentOperation(marker, initialRecord, "test", laggingSource, "RotateRoot", rotated); got.Category != "" {
		t.Fatalf("chain-one-ahead restart rejected immediate RotateRoot: %+v", got)
	}
	if got := checkEnrollmentLoad(marker, initialRecord, "test", laggingSource); got.Category != "STATE_BINDING" || got.Stage != "OPERATION_BINDING" {
		t.Fatalf("chain-one-ahead restart allowed ordinary operation: %+v", got)
	}
	foreign := initial
	foreign.Version = 3
	foreign.Length = 1200
	foreign.SHA256 = strings.Repeat("c", 64)
	state["root"] = map[string]any{"version": json.Number("3"), "sha256": foreign.SHA256, "length": json.Number("1200")}
	foreignRecord, err := canonicalJSON(state)
	if err != nil {
		t.Fatal(err)
	}
	if err := validate(foreignRecord, testClockBounds()); err != nil {
		t.Fatalf("not-in-chain record is structurally invalid: %v", err)
	}
	if got := checkEnrollmentOperation(marker, foreignRecord, "test", laggingSource, "RotateRoot", rotated); got.Category != "STATE_BINDING" || got.Stage != "OPERATION_BINDING" {
		t.Fatalf("root absent from chain accepted: %+v", got)
	}
	corruptRecord := []byte(`{"schema":1}`)
	wrongAnchor := source
	wrongAnchor.InitialRoot.SHA256 = strings.Repeat("c", 64)
	if got := checkEnrollmentLoad(marker, corruptRecord, "test", wrongAnchor); got.Category != "STATE_CORRUPT" || got.Stage != "SECURE_OPEN_READ_DECODE_VALIDATE" {
		t.Fatalf("corrupt record plus mismatched anchor = %+v, want record corruption before binding", got)
	}
}
