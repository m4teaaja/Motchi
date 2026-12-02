package repository_test

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	repository "github.com/m4teaaja/Motchi/release/repository"
)

var qaNow = time.Date(2026, 12, 2, 12, 0, 0, 0, time.UTC)

type approvalGate struct {
	role  string
	calls int
}

func (g *approvalGate) Approve(_ context.Context, req repository.ApprovalRequest) (repository.Approval, error) {
	g.calls++
	if len(req.TargetSHA256) != 64 || req.TargetLength <= 0 || len(req.EvidenceSHA256) != 64 {
		return repository.Approval{}, repository.ErrApproval
	}
	return repository.Approval{Role: g.role, Reference: "qa-approval:2026-12-02#1"}, nil
}

func TestAuthorCreatesExactSignedExportAndReloads(t *testing.T) {
	bundle, err := repository.NewQABundle(qaNow, qaNow.AddDate(0, 0, 45))
	if err != nil {
		t.Fatal(err)
	}
	g := &approvalGate{role: "automation-dev"}
	author := &repository.Author{Root: bundle.Root, Keys: bundle.Keys, Threshold: bundle.Threshold, Now: func() time.Time { return qaNow }, Approver: g}
	artifact := []byte("disposable owned standalone runtime bytes")
	req := validRequest(artifact, qaNow)
	export, err := author.Create(t.Context(), req)
	if err != nil {
		t.Fatal(err)
	}
	if g.calls != 1 {
		t.Fatalf("approval calls=%d, want 1", g.calls)
	}
	output := filepath.Join(t.TempDir(), "qa-repository")
	if err := export.Write(output); err != nil {
		t.Fatal(err)
	}
	loaded, err := repository.Load(output)
	if err != nil {
		t.Fatal(err)
	}
	pkg, err := loaded.Package(policy.Dev)
	if err != nil {
		t.Fatal(err)
	}
	if string(pkg.Target) != string(artifact) {
		t.Fatal("export target bytes changed")
	}
	if got := policy.Digest(pkg.Target); got != loaded.Index.Channels[0].Target.SHA256 {
		t.Fatalf("target hash=%s", got)
	}
	if _, err := os.Stat(filepath.Join(output, "dev-1.pem")); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("private QA signing key leaked into export")
	}
	if _, err := os.Stat(filepath.Join(output, "inventory-v1.json")); err != nil {
		t.Fatal(err)
	}
	channelMetadata := filepath.Join(output, filepath.FromSlash(loaded.Index.Channels[0].ChannelMetadata.Path))
	if err := os.WriteFile(channelMetadata, []byte("tampered"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := repository.Load(output); !errors.Is(err, repository.ErrRepository) {
		t.Fatalf("tampered channel metadata error=%v", err)
	}

	indexDir := t.TempDir()
	if err := os.WriteFile(filepath.Join(indexDir, "inventory-v1.json"), []byte(`{"schema":1,"schema":1}`), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := repository.Load(indexDir); !errors.Is(err, repository.ErrRepository) {
		t.Fatalf("duplicate index field error=%v", err)
	}
}

func TestAuthorRequiresOwnerGateForBetaAndStable(t *testing.T) {
	bundle, err := repository.NewQABundle(qaNow, qaNow.AddDate(0, 0, 45))
	if err != nil {
		t.Fatal(err)
	}
	g := &approvalGate{role: "automation-dev"}
	author := &repository.Author{Root: bundle.Root, Keys: bundle.Keys, Threshold: bundle.Threshold, Now: func() time.Time { return qaNow }, Approver: g}
	req := validRequest([]byte("qa runtime"), qaNow)
	req.Channels = []repository.ChannelRequest{{Channel: policy.Beta, RoleVersion: 1, PromotionOrdinal: 7, ApplicabilityExpiresAt: qaNow.Add(12 * time.Hour)}}
	_, err = author.Create(t.Context(), req)
	if !errors.Is(err, repository.ErrApproval) {
		t.Fatalf("beta approval error=%v", err)
	}
	if g.calls != 1 {
		t.Fatalf("approval calls=%d, want 1", g.calls)
	}
}

func TestAuthorRejectsExpiredAndRollbackInputs(t *testing.T) {
	bundle, err := repository.NewQABundle(qaNow, qaNow.AddDate(0, 0, 45))
	if err != nil {
		t.Fatal(err)
	}
	g := &approvalGate{role: "automation-dev"}
	clock := qaNow
	author := &repository.Author{Root: bundle.Root, Keys: bundle.Keys, Threshold: bundle.Threshold, Now: func() time.Time { return clock }, Approver: g}
	req := validRequest([]byte("qa runtime"), qaNow)
	bad := req
	bad.Expires = qaNow.Add(-time.Second)
	if _, err = author.Create(t.Context(), bad); !errors.Is(err, repository.ErrExpired) {
		t.Fatalf("expiry error=%v", err)
	}
	first, err := author.Create(t.Context(), req)
	if err != nil {
		t.Fatal(err)
	}
	clock = qaNow.Add(time.Minute)
	next := validRequest([]byte("qa runtime"), clock)
	next.Previous = first
	next.Versions = repository.Versions{Timestamp: 2, Snapshot: 2, Targets: 2}
	next.Channels[0].RoleVersion = 2
	if _, err = author.Create(t.Context(), next); !errors.Is(err, repository.ErrRollback) {
		t.Fatalf("ordinal replay error=%v", err)
	}
}

func TestBootstrapFenceAllowsOnlyExactRecovery(t *testing.T) {
	keyDirectory := t.TempDir()
	output := filepath.Join(t.TempDir(), "first-export")
	request := validRequest([]byte("disposable bootstrap fixture"), qaNow)
	root := []byte("disposable enrolled QA root")
	if err := repository.ClaimQABootstrap(keyDirectory, root, request, "qa-run:1", output); err != nil {
		t.Fatalf("initial bootstrap claim: %v", err)
	}
	if err := repository.ClaimQABootstrap(keyDirectory, root, request, "qa-run:1", output); err != nil {
		t.Fatalf("same-intent recovery: %v", err)
	}
	changed := request
	changed.Artifact = []byte("different artifact")
	if err := repository.ClaimQABootstrap(keyDirectory, root, changed, "qa-run:1", filepath.Join(t.TempDir(), "second-export")); !errors.Is(err, repository.ErrBootstrap) {
		t.Fatalf("second bootstrap error=%v", err)
	}
	if _, err := os.Stat(filepath.Join(keyDirectory, "bootstrap-v1.json")); err != nil {
		t.Fatalf("bootstrap fence missing: %v", err)
	}
}

func validRequest(artifact []byte, now time.Time) repository.Request {
	sha := policy.Digest(artifact)
	commit := "6634a84d5f3b7515c3c0334a41d14f278566a0a6"
	checks := []map[string]string{}
	for _, name := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		checks = append(checks, map[string]string{"name": name, "conclusion": "success"})
	}
	evidence := map[string]any{
		"schema": 1, "kind": "ci-evidence",
		"source":            map[string]any{"repository": "m4teaaja/Motchi", "commit": commit, "ref": "refs/heads/codex/standalone-release", "tag": nil},
		"build":             map[string]any{"toolchainLockSha256": string(make([]byte, 0)), "matchesLock": true, "invocations": []string{"disposable QA signer test"}},
		"artifacts":         []map[string]any{{"name": "motchi-standalone-windows-x64.exe", "kind": "standalone-runtime-exe", "platform": "windows-x64", "sha256": sha, "length": len(artifact)}},
		"ci":                map[string]any{"provider": "github-actions", "workflow": ".github/workflows/ci.yml", "runId": 1, "runAttempt": 1, "event": "workflow_dispatch", "checks": checks, "gate": map[string]string{"name": "ci-gate", "conclusion": "success"}},
		"tests":             []map[string]any{{"id": "Q01", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable fixture", "artifactSha256": sha}, {"id": "Q12", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable fixture", "artifactSha256": sha}},
		"channelAssignment": nil,
	}
	// This signer fixture uses structurally valid but not real run evidence; it
	// never leaves the test and cannot be promoted by the QA authoring CLI.
	evidence["build"].(map[string]any)["toolchainLockSha256"] = stringRepeat('c', 64)
	raw, _ := json.Marshal(evidence)
	return repository.Request{Environment: policy.Test, Artifact: artifact, LogicalName: "motchi-standalone-windows-x64.exe", DisplayVersion: "0.1.0-dev.1",
		SourceCommit: commit, RuntimeABI: policy.RuntimeABI{Major: 1, MinMinor: 0, MaxMinor: 65535}, Profiles: []string{"standalone-dev-windows-x64"}, MinOSBuild: 22000,
		Expires: now.Add(24 * time.Hour), Versions: repository.Versions{Timestamp: 1, Snapshot: 1, Targets: 1}, Evidence: raw,
		Channels: []repository.ChannelRequest{{Channel: policy.Dev, RoleVersion: 1, PromotionOrdinal: 7, ApplicabilityExpiresAt: now.Add(12 * time.Hour)}}}
}

func stringRepeat(ch byte, n int) string {
	b := make([]byte, n)
	for i := range b {
		b[i] = ch
	}
	return string(b)
}
