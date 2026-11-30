package provisioner

import (
	"testing"
	"time"
)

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

func TestHTTPV2StrictJSONRejectsCaseVariantFields(t *testing.T) {
	var out struct {
		Error string `json:"error"`
	}
	if err := decodeStrict([]byte(`{"Error":"authentication_failed"}`), &out); err == nil {
		t.Fatal("case-variant JSON member accepted")
	}
	if err := decodeStrict([]byte(`{"error":"authentication_failed"}`), &out); err != nil {
		t.Fatalf("exact member rejected: %v", err)
	}
}

func TestValidV2SessionHonorsRememberFlag(t *testing.T) {
	now := time.Now().UTC()
	base := v2Session{
		Access:    "JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc",
		Account:   "123456789012345678",
		Device:    "acacacacacacacacacacacacacacacac",
		Grants:    []Channel{Stable},
		ExpiresAt: now.Add(time.Minute).Format("2006-01-02T15:04:05Z"),
	}
	if !validV2Session(base, now, false) {
		t.Fatal("interactive session without refresh rejected")
	}
	withRefresh := base
	withRefresh.Refresh = "KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"
	if validV2Session(withRefresh, now, false) {
		t.Fatal("interactive accepted an unexpected refresh token")
	}
	if !validV2Session(withRefresh, now, true) {
		t.Fatal("remembered session with refresh rejected")
	}
	if validV2Session(base, now, true) {
		t.Fatal("remembered session missing refresh accepted")
	}
}
