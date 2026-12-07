package tuf_test

import (
	"bytes"
	"context"
	"crypto/sha512"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

// Reformat a selected custom field after signing. The channel signature
// remains canonical, and makeRepository binds the resulting raw role bytes.
func padSignedCustom(t *testing.T, channel []byte, part string, rawSize int) []byte {
	t.Helper()
	var envelope struct {
		Signed struct {
			Targets map[string]struct {
				Custom json.RawMessage
			}
		}
	}
	must(t, json.Unmarshal(channel, &envelope))
	for path, entry := range envelope.Signed.Targets {
		if strings.HasSuffix(path, ".assignment.json") != (part == "assignment") {
			continue
		}
		raw := entry.Custom
		if part == "runtime-inner" {
			var wrapped map[string]json.RawMessage
			must(t, json.Unmarshal(raw, &wrapped))
			raw = wrapped["motchi"]
		}
		if len(raw) >= rawSize || bytes.Count(channel, raw) != 1 || raw[0] != '{' {
			t.Fatal("fixture cannot identify a unique custom object to pad")
		}
		padded := []byte{'{'}
		padded = append(padded, bytes.Repeat([]byte{' '}, rawSize-len(raw))...)
		padded = append(padded, raw[1:]...)
		return bytes.Replace(channel, raw, padded, 1)
	}
	t.Fatal("fixture has no matching custom field")
	return nil
}

func TestNativeVerifierBindingParity(t *testing.T) {
	keys := fixtureKeys(t)
	baseOptions := applicableOptions(now.Add(30 * time.Minute))
	base := makeRepository(t, keys, baseOptions)
	secondaryDigest := sha512.Sum512(base.target)
	exe := os.Getenv("MOTCHI_NATIVE_VERIFIER_TEST_EXE")
	if exe != "" && !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_VERIFIER_TEST_EXE must be an absolute path")
	}

	cases := []struct {
		name, stage, failure string
		hashName             string
		hash                 []byte
		rawSize              int
		customPart           string
		emptyPayload         bool
	}{
		{name: "both-signed-hashes-match", stage: "accepted", hashName: "sha512", hash: secondaryDigest[:]},
		{name: "secondary-signed-hash-mismatch", stage: "payload", failure: "target", hashName: "sha512", hash: make([]byte, sha512.Size)},
		{name: "secondary-signed-hash-wrong-length", stage: "payload", failure: "target", hashName: "sha512", hash: make([]byte, sha512.Size-1)},
		{name: "empty-target-payload", stage: "payload", failure: "target", emptyPayload: true},
		{name: "unsupported-signed-hash", stage: "payload", failure: "target", hashName: "unsupported", hash: secondaryDigest[:]},
		{name: "runtime-custom-at-wrapper-limit", stage: "accepted", rawSize: policy.MaxTargetCustomBytes + 64},
		{name: "runtime-custom-over-wrapper-limit", stage: "metadata", failure: "invalid", rawSize: policy.MaxTargetCustomBytes + 65},
		{name: "runtime-custom-at-inner-limit", stage: "accepted", rawSize: policy.MaxTargetCustomBytes, customPart: "runtime-inner"},
		{name: "runtime-custom-over-inner-limit", stage: "metadata", failure: "invalid", rawSize: policy.MaxTargetCustomBytes + 1, customPart: "runtime-inner"},
		{name: "assignment-custom-at-limit", stage: "accepted", rawSize: policy.MaxAssignmentCustomBytes, customPart: "assignment"},
		{name: "assignment-custom-over-limit", stage: "metadata", failure: "invalid", rawSize: policy.MaxAssignmentCustomBytes + 1, customPart: "assignment"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			opts := baseOptions
			if tc.hashName != "" {
				opts.editRuntimeEntry = func(entry *metadata.TargetFiles) {
					entry.Hashes[tc.hashName] = tc.hash
				}
			}
			if tc.rawSize != 0 {
				opts.editChannelBytes = func(raw []byte) []byte {
					return padSignedCustom(t, raw, tc.customPart, tc.rawSize)
				}
			}
			repo := makeRepository(t, keys, opts)
			p := newPipeline(t, base.root)
			state, err := p.store.Snapshot(context.Background())
			must(t, err)
			payload := repo.target
			if tc.emptyPayload {
				payload = nil
			}
			input := nativeParityInput{Bundle: repo.bundle, State: state, Host: host(), Now: now, Clock: p.store.ClockPolicy,
				Requested: repo.name, ObservedPath: "dev/" + repo.name, Payload: payload}
			result := nativeParityOracle(t, p, input)
			if result.Stage != tc.stage || result.Error != tc.failure {
				t.Fatalf("oracle stage/error = %s/%s; want %s/%s", result.Stage, result.Error, tc.stage, tc.failure)
			}
			requests := 1
			if tc.stage == "metadata" {
				requests = 0
			}
			if result.TargetRequests != requests {
				t.Fatalf("oracle target requests = %d, want %d", result.TargetRequests, requests)
			}
			if exe != "" {
				compareNativeParity(t, exe, nativeParityVector{tc.name, input, result})
			}
		})
	}
}

func TestNativeVerifierBoundaryParity(t *testing.T) {
	keys := fixtureKeys(t)
	baseOptions := applicableOptions(now.Add(30 * time.Minute))
	base := makeRepository(t, keys, baseOptions)
	exe := os.Getenv("MOTCHI_NATIVE_VERIFIER_TEST_EXE")
	if exe != "" && !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_VERIFIER_TEST_EXE must be an absolute path")
	}

	date := func(year int) time.Time { return time.Date(year, 1, 1, 0, 0, 0, 0, time.UTC) }
	cases := []struct {
		name, stage, failure string
		timestampExpiry      time.Time
		applicabilityExpiry  time.Time
		depth                int
	}{
		{name: "expired-role-before-unix-nanosecond-range", stage: "metadata", failure: "expired", timestampExpiry: date(1450)},
		{name: "current-role-after-unix-nanosecond-range", stage: "accepted", timestampExpiry: date(2500)},
		{name: "expired-assignment-before-unix-nanosecond-range", stage: "metadata", failure: "expired", applicabilityExpiry: date(1450)},
		{name: "current-assignment-after-unix-nanosecond-range", stage: "accepted", applicabilityExpiry: date(2500)},
		{name: "scalar-at-depth-limit", stage: "accepted", depth: 24},
		{name: "scalar-over-depth-limit", stage: "metadata", failure: "metadata", depth: 25},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			opts := baseOptions
			opts.expires = tc.timestampExpiry
			if !tc.applicabilityExpiry.IsZero() {
				opts.applicabilityExpires = tc.applicabilityExpiry
			}
			repo := makeRepository(t, keys, opts)
			if tc.depth != 0 {
				// Add an unsigned envelope member to isolate the document-depth check.
				arrays := tc.depth - 2
				prefix := `{"depth":` + strings.Repeat("[", arrays) + "0" + strings.Repeat("]", arrays) + ","
				repo.bundle.Timestamp = append([]byte(prefix), repo.bundle.Timestamp[1:]...)
			}
			p := newPipeline(t, base.root)
			state, err := p.store.Snapshot(context.Background())
			must(t, err)
			input := nativeParityInput{Bundle: repo.bundle, State: state, Host: host(), Now: now, Clock: p.store.ClockPolicy,
				Requested: repo.name, ObservedPath: "dev/" + repo.name, Payload: repo.target}
			result := nativeParityOracle(t, p, input)
			if result.Stage != tc.stage || result.Error != tc.failure {
				t.Fatalf("oracle stage/error = %s/%s; want %s/%s", result.Stage, result.Error, tc.stage, tc.failure)
			}
			if exe != "" {
				compareNativeParity(t, exe, nativeParityVector{tc.name, input, result})
			}
		})
	}
}
