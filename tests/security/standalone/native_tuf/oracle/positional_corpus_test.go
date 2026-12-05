package native_tuf_test

import (
	"context"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"
)

func TestPositionalCorpusChecksOracleExpectations(t *testing.T) {
	exe := os.Getenv("MOTCHI_NATIVE_VERIFIER_TEST_EXE")
	if exe == "" {
		t.Skip("native positional corpus check NOT_RUN; verifier executable not supplied")
	}
	if !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_VERIFIER_TEST_EXE must be an absolute path")
	}

	cases := []struct {
		name        string
		expectation string
		wantSuccess bool
	}{
		{name: "matching expectation", expectation: `{"stage":"metadata","error":"metadata","targetRequests":0,"state":null,"verified":null}`, wantSuccess: true},
		{name: "wrong expectation", expectation: `{"stage":"accepted","error":"none","targetRequests":0,"state":null,"verified":null}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			corpus := []struct {
				Name     string          `json:"name"`
				Input    json.RawMessage `json:"input"`
				Expected json.RawMessage `json:"expected"`
			}{{Name: "missing required metadata", Input: json.RawMessage(`{}`), Expected: json.RawMessage(tc.expectation)}}
			raw, err := json.Marshal(corpus)
			if err != nil {
				t.Fatal(err)
			}
			path := filepath.Join(t.TempDir(), "corpus.json")
			if err := os.WriteFile(path, raw, 0600); err != nil {
				t.Fatal(err)
			}
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, exe, path)
			cmd.Dir = t.TempDir()
			output, err := cmd.CombinedOutput()
			if tc.wantSuccess && err != nil {
				t.Fatalf("positional corpus invocation failed: %v; output=%s", err, output)
			}
			if !tc.wantSuccess && err == nil {
				t.Fatalf("positional corpus invocation accepted wrong expectation; output=%s", output)
			}
		})
	}
}
