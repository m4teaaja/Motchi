package provisioner

import "testing"

func TestHTTPV2StrictJSONRejectsDuplicatesAndExcessDepth(t *testing.T) {
	var out struct {
		Error string `json:"error"`
	}
	if err := decodeStrict([]byte(`{"error":"one","error":"two"}`), &out); err == nil {
		t.Fatal("duplicate JSON member accepted")
	}
	deep := []byte(`{"a":{"b":{"c":{"d":{"e":{"f":{"g":{"h":{"i":{"j":{"k":{"l":{"m":0}}}}}}}}}}}}`)
	if err := scanStrictJSON(deep); err == nil {
		t.Fatal("JSON nesting above contract limit accepted")
	}
	if err := decodeStrict([]byte{0xef, 0xbb, 0xbf, '{', '}'}, &out); err == nil {
		t.Fatal("UTF-8 BOM accepted")
	}
}
