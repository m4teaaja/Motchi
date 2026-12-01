package provisioner

import (
	"encoding/json"
	"errors"
	"testing"
)

func targetsDocument(t *testing.T, names ...string) []byte {
	t.Helper()
	targets := make(map[string]struct{}, len(names))
	for _, name := range names {
		targets["stable/"+name] = struct{}{}
	}
	raw, err := json.Marshal(struct {
		Signed struct {
			Targets map[string]struct{} `json:"targets"`
		} `json:"signed"`
	}{Signed: struct {
		Targets map[string]struct{} `json:"targets"`
	}{Targets: targets}})
	if err != nil {
		t.Fatal(err)
	}
	return raw
}

func TestSingleTargetSkipsMatchingAssignmentCompanion(t *testing.T) {
	target := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.exe"
	for _, names := range [][]string{
		{target}, // frozen single-runtime fixture remains compatible
		{target, target + ".assignment.json"},
	} {
		got, err := singleTarget(targetsDocument(t, names...), Stable)
		if err != nil || got != target {
			t.Fatalf("singleTarget(%v) = %q, %v; want %q, nil", names, got, err, target)
		}
	}
}

func TestSingleTargetRejectsAmbiguousRuntimeTargets(t *testing.T) {
	first := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.exe"
	second := "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.exe"
	_, err := singleTarget(targetsDocument(t, first, first+".assignment.json", second), Stable)
	var got *Failure
	if !errors.As(err, &got) || got.Code != CodeNoTarget {
		t.Fatalf("singleTarget with two runtimes = %v; want CodeNoTarget", err)
	}
}

func TestSingleTargetRejectsUnpairedAssignmentCompanion(t *testing.T) {
	target := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.exe"
	_, err := singleTarget(targetsDocument(t, target+".assignment.json"), Stable)
	var got *Failure
	if !errors.As(err, &got) || got.Code != CodeNoTarget {
		t.Fatalf("singleTarget with orphan companion = %v; want CodeNoTarget", err)
	}
}
