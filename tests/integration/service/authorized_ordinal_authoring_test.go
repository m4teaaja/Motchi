package service_test

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	repository "github.com/m4teaaja/Motchi/release/repository"
	svc "github.com/m4teaaja/Motchi/service"
)

type recordingDevApproval struct {
	requests []repository.ApprovalRequest
}

func (g *recordingDevApproval) Approve(_ context.Context, req repository.ApprovalRequest) (repository.Approval, error) {
	g.requests = append(g.requests, req)
	return repository.Approval{Role: "automation-dev", Reference: "qa-ordinal-fixture:1"}, nil
}

func TestAuthorizedHigherOrdinalAndChannelVersionRebindSameRuntime(t *testing.T) {
	now := qaUTC
	keys, err := repository.NewQABundle(now, now.Add(45*24*time.Hour))
	releaseMust(t, err)
	approver := &recordingDevApproval{}
	author := &repository.Author{
		Root: keys.Root, Keys: keys.Keys, Threshold: keys.Threshold,
		Now: func() time.Time { return now }, Approver: approver,
	}
	artifact := []byte("disposable owned standalone runtime bytes")
	request := authorizedOrdinalRequest(artifact, now)
	first, err := author.Create(t.Context(), request)
	releaseMust(t, err)
	firstPackage, err := first.Package(policy.Dev)
	releaseMust(t, err)

	// An authorized role re-sign cannot change channel identity at the accepted ordinal.
	sameOrdinal := authorizedOrdinalRequest(artifact, now)
	sameOrdinal.Previous = first
	sameOrdinal.Versions = repository.Versions{Timestamp: 2, Snapshot: 2, Targets: 2}
	sameOrdinal.Channels[0].RoleVersion = 2
	if _, err := author.Create(t.Context(), sameOrdinal); err != repository.ErrRollback {
		t.Fatalf("same-ordinal channel-role change error=%v, want rollback", err)
	}
	if len(approver.requests) != 1 {
		t.Fatalf("same-ordinal rejected request reached approval gate: calls=%d", len(approver.requests))
	}

	now = now.Add(time.Minute)
	next := authorizedOrdinalRequest(artifact, now)
	next.Previous = first
	next.Versions = repository.Versions{Timestamp: 2, Snapshot: 2, Targets: 2}
	next.Channels[0].PromotionOrdinal = 13
	next.Channels[0].RoleVersion = 2
	second, err := author.Create(t.Context(), next)
	releaseMust(t, err)
	secondPackage, err := second.Package(policy.Dev)
	releaseMust(t, err)
	if !bytes.Equal(firstPackage.Target, secondPackage.Target) {
		t.Fatal("higher ordinal changed runtime bytes")
	}
	if bytes.Equal(firstPackage.Assignment, secondPackage.Assignment) || bytes.Equal(firstPackage.Bundle.Channel, secondPackage.Bundle.Channel) {
		t.Fatal("higher ordinal did not produce a newly signed assignment and channel role")
	}
	if len(approver.requests) != 2 || approver.requests[0].Ordinal != 7 || approver.requests[1].Ordinal != 13 ||
		approver.requests[0].Channel != policy.Dev || approver.requests[1].Channel != policy.Dev ||
		approver.requests[0].Environment != policy.Test || approver.requests[1].Environment != policy.Test ||
		approver.requests[0].TargetSHA256 != policy.Digest(artifact) || approver.requests[1].TargetSHA256 != policy.Digest(artifact) {
		t.Fatalf("approval requests did not bind the exact dev/test target and ordinals: %+v", approver.requests)
	}

	h := newAuthTest(t)
	root := policy.MetadataIdentity{Version: 1, Length: int64(len(keys.Root)), SHA256: policy.Digest(keys.Root)}
	inventory, err := svc.NewSignedInventory(policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root,
		func() time.Time { utc, _ := h.clock.now(); return utc }, h.repo.audit)
	releaseMust(t, err)
	input := func(pkg repository.Package) svc.ReleaseInput {
		return svc.ReleaseInput{Channel: svc.Dev, Name: pkg.Name, TUF: pkg.Bundle, Assignment: pkg.Assignment, Evidence: pkg.Evidence,
			Open: func(context.Context) (io.ReadCloser, error) { return io.NopCloser(bytes.NewReader(pkg.Target)), nil }}
	}
	if err := inventory.Activate(t.Context(), []svc.ReleaseInput{input(firstPackage)}); err != nil {
		t.Fatalf("initial exact assignment activation failed: %v", err)
	}
	if err := inventory.Activate(t.Context(), []svc.ReleaseInput{input(secondPackage)}); err != nil {
		t.Fatalf("authorized higher ordinal activation failed: %v", err)
	}
	image := h.repo.audit.Image()
	if len(image.Records) != 2 {
		t.Fatalf("activation audit records=%d, want 2", len(image.Records))
	}
	initial, promoted := image.Records[0].DiscordAudit.Release[2], image.Records[1].DiscordAudit.Release[2]
	if initial.Ordinal != 7 || initial.RoleVersion != 1 || promoted.Ordinal != 13 || promoted.RoleVersion != 2 ||
		initial.TargetSHA256 != promoted.TargetSHA256 || initial.AssignmentSHA256 == promoted.AssignmentSHA256 ||
		initial.RoleSHA256 == promoted.RoleSHA256 {
		t.Fatalf("audit did not retain the exact rebind proof: initial=%+v promoted=%+v", initial, promoted)
	}
}

func authorizedOrdinalRequest(artifact []byte, now time.Time) repository.Request {
	sha := policy.Digest(artifact)
	commit := "0010f3083a253789f84210bc08d7a067c53ea16d"
	checks := []map[string]string{}
	for _, name := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		checks = append(checks, map[string]string{"name": name, "conclusion": "success"})
	}
	evidence := map[string]any{
		"schema": 1, "kind": "ci-evidence",
		"source":    map[string]any{"repository": "m4teaaja/Motchi", "commit": commit, "ref": "refs/heads/codex/s09-authorized-ordinal-fixture", "tag": nil},
		"build":     map[string]any{"toolchainLockSha256": string(bytes.Repeat([]byte{'c'}, 64)), "matchesLock": true, "invocations": []string{"disposable signed authorization fixture"}},
		"artifacts": []map[string]any{{"name": "motchi-standalone-windows-x64.exe", "kind": "standalone-runtime-exe", "platform": "windows-x64", "sha256": sha, "length": len(artifact)}},
		"ci":        map[string]any{"provider": "github-actions", "workflow": ".github/workflows/ci.yml", "runId": 1, "runAttempt": 1, "event": "workflow_dispatch", "checks": checks, "gate": map[string]string{"name": "ci-gate", "conclusion": "success"}},
		"tests": []map[string]any{
			{"id": "Q01", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable fixture", "artifactSha256": sha},
			{"id": "Q12", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable fixture", "artifactSha256": sha},
		},
		"channelAssignment": nil,
	}
	raw, _ := json.Marshal(evidence)
	return repository.Request{
		Environment: policy.Test, Artifact: bytes.Clone(artifact), LogicalName: "motchi-standalone-windows-x64.exe", DisplayVersion: "0.1.0-dev.1",
		SourceCommit: commit, RuntimeABI: policy.RuntimeABI{Major: 1, MinMinor: 0, MaxMinor: 65535}, Profiles: []string{"standalone-dev-windows-x64"}, MinOSBuild: 22000,
		Expires: now.Add(24 * time.Hour), Versions: repository.Versions{Timestamp: 1, Snapshot: 1, Targets: 1}, Evidence: raw,
		Channels: []repository.ChannelRequest{{Channel: policy.Dev, RoleVersion: 1, PromotionOrdinal: 7, ApplicabilityExpiresAt: now.Add(12 * time.Hour)}},
	}
}
