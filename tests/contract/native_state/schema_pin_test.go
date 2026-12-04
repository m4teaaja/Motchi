package native_state

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"testing"
)

// The mutation test proves that each constraint in the schema has an effect, but
// it reads the limits from the schema itself. This pin makes any change to a
// constraint fail until it is deliberately reviewed against the contract text.
// Descriptions are excluded; encoding/json writes map keys in sorted order.
const reviewedSchemaConstraintsSHA256 = "e2590675202a61efa83cb0c513d6081f2a24979bfb12b9ebdf40e3466102cb80"

func TestStateSchemaConstraintsArePinned(t *testing.T) {
	raw, err := json.Marshal(withoutDescriptions(schemaFile(t)))
	if err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256(raw)
	if got := hex.EncodeToString(sum[:]); got != reviewedSchemaConstraintsSHA256 {
		t.Fatalf("schema constraints changed: got %s; review against the contract text before updating the pin", got)
	}
}

func withoutDescriptions(value any) any {
	switch node := value.(type) {
	case map[string]any:
		out := make(map[string]any, len(node))
		for key, child := range node {
			if key != "description" {
				out[key] = withoutDescriptions(child)
			}
		}
		return out
	case []any:
		out := make([]any, len(node))
		for i, child := range node {
			out[i] = withoutDescriptions(child)
		}
		return out
	default:
		return value
	}
}
