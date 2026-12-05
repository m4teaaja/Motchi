package native_tuf_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

type payloadParityInput struct {
	Bundle       tuf.Bundle         `json:"bundle"`
	RootBefore   []byte             `json:"rootBefore,omitempty"`
	State        policy.State       `json:"state"`
	Host         policy.Host        `json:"host"`
	Now          time.Time          `json:"now"`
	Clock        policy.ClockPolicy `json:"clock"`
	Requested    string             `json:"requested"`
	ObservedPath string             `json:"observedPath"`
	Payload      []byte             `json:"payload"`
}

func TestEmptyPayloadEncodingsMatchGoCorpus(t *testing.T) {
	exe := os.Getenv("MOTCHI_NATIVE_VERIFIER_TEST_EXE")
	corpusPath := os.Getenv("MOTCHI_NATIVE_VERIFIER_CORPUS")
	if exe == "" || corpusPath == "" {
		t.Skip("native empty-payload corpus check NOT_RUN; verifier executable and generated Go corpus are required")
	}
	if !filepath.IsAbs(exe) || !filepath.IsAbs(corpusPath) {
		t.Fatal("native verifier executable and corpus paths must be absolute")
	}
	rawCorpus, err := os.ReadFile(corpusPath)
	if err != nil {
		t.Fatal(err)
	}
	var vectors []struct {
		Name  string          `json:"name"`
		Input json.RawMessage `json:"input"`
	}
	if err := json.Unmarshal(rawCorpus, &vectors); err != nil {
		t.Fatal(err)
	}
	var accepted json.RawMessage
	for _, vector := range vectors {
		if vector.Name == "accepted" {
			accepted = vector.Input
			break
		}
	}
	if len(accepted) == 0 {
		t.Fatal("Go parity corpus is missing its accepted vector")
	}

	cases := []struct {
		name    string
		payload string
	}{
		{name: "empty-base64", payload: `""`},
		{name: "nil-payload", payload: "null"},
	}
	fileVectors := make([]json.RawMessage, 0, len(cases))
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var input payloadParityInput
			if err := json.Unmarshal(accepted, &input); err != nil {
				t.Fatal(err)
			}
			inputRaw, err := json.Marshal(input)
			if err != nil {
				t.Fatal(err)
			}
			var inputObject map[string]json.RawMessage
			if err := json.Unmarshal(inputRaw, &inputObject); err != nil {
				t.Fatal(err)
			}
			inputObject["payload"] = json.RawMessage(tc.payload)
			inputRaw, err = json.Marshal(inputObject)
			if err != nil {
				t.Fatal(err)
			}
			if err := json.Unmarshal(inputRaw, &input); err != nil {
				t.Fatal(err)
			}

			effective, err := input.Clock.Check(input.Now, input.State.LastTrustedNano)
			if err != nil {
				t.Fatalf("Go clock check failed before payload verification: %v", err)
			}
			verified, err := tuf.VerifyApplicable(input.State.Root, input.Bundle, input.Host,
				input.Requested, effective)
			if err != nil {
				t.Fatalf("Go metadata oracle rejected payload fixture: %v", err)
			}
			if err := verified.VerifyBytes(input.ObservedPath, input.Payload); !errors.Is(err, tuf.ErrTarget) {
				t.Fatalf("Go payload error = %v; want target failure for empty payload", err)
			}
			var result struct {
				Stage          string `json:"stage"`
				Error          string `json:"error"`
				TargetRequests int    `json:"targetRequests"`
			}
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, exe, "--parity-stdin")
			cmd.Stdin = bytes.NewReader(inputRaw)
			cmd.Dir = t.TempDir()
			output, err := cmd.Output()
			if err != nil {
				t.Fatalf("native verifier failed: %v", err)
			}
			if err := json.Unmarshal(output, &result); err != nil {
				t.Fatal(err)
			}
			if result.Stage != "payload" || result.Error != "target" || result.TargetRequests != 1 {
				t.Fatalf("native %s result = %+v; want payload/target after one target request", tc.name, result)
			}
			wrapper, err := json.Marshal(struct {
				Name  string          `json:"name"`
				Input json.RawMessage `json:"input"`
			}{Name: tc.name, Input: inputRaw})
			if err != nil {
				t.Fatal(err)
			}
			fileVectors = append(fileVectors, wrapper)
		})
	}

	fileRaw := []byte{'['}
	for i, vector := range fileVectors {
		if i != 0 {
			fileRaw = append(fileRaw, ',')
		}
		fileRaw = append(fileRaw, vector...)
	}
	fileRaw = append(fileRaw, ']')
	corpusFile := filepath.Join(t.TempDir(), "empty-payload-corpus.json")
	if err := os.WriteFile(corpusFile, fileRaw, 0600); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, "--parity-file", corpusFile)
	cmd.Dir = t.TempDir()
	output, err := cmd.Output()
	if err != nil {
		t.Fatalf("native file-corpus mode failed: %v", err)
	}
	var results []struct {
		Stage string `json:"stage"`
		Error string `json:"error"`
	}
	if err := json.Unmarshal(output, &results); err != nil {
		t.Fatal(err)
	}
	if len(results) != len(cases) {
		t.Fatalf("file-corpus results = %d; want %d", len(results), len(cases))
	}
	for i, result := range results {
		if result.Stage != "payload" || result.Error != "target" {
			t.Fatalf("file-corpus case %s = %+v; want payload/target", cases[i].name, result)
		}
	}
	ctx, cancel = context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	roleCmd := exec.CommandContext(ctx, exe, "--role-work")
	roleCmd.Dir = t.TempDir()
	roleOutput, err := roleCmd.Output()
	if err != nil || !strings.Contains(string(roleOutput), "PASS: duplicate and unknown key IDs reject") {
		t.Fatalf("native --role-work mode failed: %v; output=%s", err, roleOutput)
	}
	ctx, cancel = context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	malformedCmd := exec.CommandContext(ctx, exe, "--parity-stdin")
	malformedCmd.Stdin = strings.NewReader(`{"outer":`)
	malformedCmd.Dir = t.TempDir()
	if output, err := malformedCmd.Output(); err == nil {
		t.Fatalf("native accepted malformed outer JSON with output %s", output)
	} else if exitError, ok := err.(*exec.ExitError); !ok || exitError.ExitCode() != 1 {
		t.Fatalf("malformed outer JSON exit = %v; want 1", err)
	}
}
