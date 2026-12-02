package slice_test

import (
	"context"
	"encoding/json"
	"io"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	repository "github.com/m4teaaja/Motchi/release/repository"
	svc "github.com/m4teaaja/Motchi/service"
)

const inventoryLogical = "motchi-standalone-windows-x64.exe"

type signedFixture struct {
	t       *testing.T
	payload string
	export  *repository.Export
	root    []byte
	rootID  policy.MetadataIdentity
}

func newSignedFixture(t *testing.T, payload string) *signedFixture {
	now := time.Now().UTC().Truncate(time.Second)
	bundle, err := repository.NewQABundle(now, now.AddDate(0, 0, 45))
	if err != nil {
		t.Fatal(err)
	}
	commit := strings.Repeat("a", 40)
	artifact := []byte(payload)
	evidenceBytes := []byte(jsonText(fixtureEvidence(payload)))
	author := &repository.Author{Root: bundle.Root, Keys: bundle.Keys, Threshold: bundle.Threshold,
		Now: func() time.Time { return now }, Approver: fixtureDevApproval{}}
	export, err := author.Create(t.Context(), repository.Request{
		Environment: policy.Test, Artifact: artifact, LogicalName: inventoryLogical, DisplayVersion: "0.1.0-dev.1",
		SourceCommit: commit, RuntimeABI: policy.RuntimeABI{Major: 1, MinMinor: 0, MaxMinor: 65535},
		Profiles: []string{"standalone-dev-windows-x64"}, MinOSBuild: 22000, Expires: now.Add(time.Hour),
		Versions: repository.Versions{Timestamp: 1, Snapshot: 1, Targets: 1}, Evidence: evidenceBytes,
		Channels: []repository.ChannelRequest{{Channel: policy.Dev, RoleVersion: 1, PromotionOrdinal: 12, ApplicabilityExpiresAt: now.Add(30 * time.Minute)}},
	})
	if err != nil {
		t.Fatalf("author signed QA fixture: %v", err)
	}
	directory := filepath.Join(t.TempDir(), "inventory")
	if err := export.Write(directory); err != nil {
		t.Fatalf("write QA fixture: %v", err)
	}
	export, err = repository.Load(directory)
	if err != nil {
		t.Fatalf("load QA fixture: %v", err)
	}
	f := &signedFixture{t: t, payload: payload, export: export, root: bundle.Root}
	f.rootID = policy.MetadataIdentity{Version: 1, Length: int64(len(f.root)), SHA256: policy.Digest(f.root)}
	return f
}

type fixtureDevApproval struct{}

func (fixtureDevApproval) Approve(_ context.Context, req repository.ApprovalRequest) (repository.Approval, error) {
	if req.Environment != policy.Test || req.Channel != policy.Dev || req.TargetLength <= 0 || len(req.TargetSHA256) != 64 || len(req.EvidenceSHA256) != 64 {
		return repository.Approval{}, repository.ErrApproval
	}
	return repository.Approval{Role: "automation-dev", Reference: "qa-fixture:author"}, nil
}

type record = map[string]any

// fixtureEvidence binds only local disposable bytes. It is not accepted run
// evidence and is never used by the QA CLI or any shared/persisted repository.
func fixtureEvidence(image string) record {
	digest := policy.Digest([]byte(image))
	source := strings.Repeat("a", 40)
	checks := []record{}
	for _, n := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		checks = append(checks, record{"name": n, "conclusion": "success"})
	}
	return record{"schema": 1, "kind": "ci-evidence", "source": record{"repository": "m4teaaja/Motchi", "commit": source,
		"ref": "refs/heads/codex/standalone-release", "tag": nil},
		"build":     record{"toolchainLockSha256": strings.Repeat("c", 64), "matchesLock": true, "invocations": []string{"S09a fixture only"}},
		"artifacts": []record{{"name": inventoryLogical, "kind": "standalone-runtime-exe", "platform": "windows-x64", "length": len(image), "sha256": digest}},
		"ci": record{"provider": "github-actions", "workflow": ".github/workflows/ci.yml", "runId": 1, "runAttempt": 1, "event": "workflow_dispatch", "checks": checks,
			"gate": record{"name": "ci-gate", "conclusion": "success"}},
		"tests":             []record{{"id": "Q01", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "S09a fixture only", "artifactSha256": digest}, {"id": "Q12", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "S09a fixture only", "artifactSha256": digest}},
		"channelAssignment": nil}
}

// input adapts the authoring export to the S07 ReleaseInput. The harness then
// verifies it with SignedInventory and drives the real provisioning path.
func (f *signedFixture) input(version int64) svc.ReleaseInput {
	if version != 1 {
		f.t.Fatalf("unexpected fixture version %d", version)
	}
	pkg, err := f.export.Package(policy.Dev)
	if err != nil {
		f.t.Fatalf("QA fixture package: %v", err)
	}
	return svc.ReleaseInput{Channel: svc.Dev, Name: pkg.Name, TUF: pkg.Bundle, Assignment: pkg.Assignment, Evidence: pkg.Evidence, Open: func(context.Context) (io.ReadCloser, error) {
		return io.NopCloser(strings.NewReader(f.payload)), nil
	}}
}

func jsonText(v any) string { b, _ := json.Marshal(v); return string(b) }
