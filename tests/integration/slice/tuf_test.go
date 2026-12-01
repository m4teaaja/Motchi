package slice_test

import (
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/json"
	"io"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	svc "github.com/m4teaaja/Motchi/service"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

const inventoryLogical = "motchi-standalone-windows-x64.exe"

type releaseKey struct {
	pub    *metadata.Key
	signer signature.Signer
}

type signedFixture struct {
	t       *testing.T
	payload string
	keys    map[string]releaseKey
	root    []byte
	rootID  policy.MetadataIdentity
	name    string
}

func newSignedFixture(t *testing.T, payload string) *signedFixture {
	f := &signedFixture{t: t, payload: payload, keys: make(map[string]releaseKey)}
	root := metadata.Root(time.Now().Add(time.Hour))
	for _, role := range []string{"root", "timestamp", "snapshot", "targets", "stable", "beta", "dev"} {
		pub, priv, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		key, err := metadata.KeyFromPublicKey(pub)
		if err != nil {
			t.Fatal(err)
		}
		signer, err := signature.LoadSigner(priv, crypto.Hash(0))
		if err != nil {
			t.Fatal(err)
		}
		f.keys[role] = releaseKey{key, signer}
		switch role {
		case "root", "timestamp", "snapshot", "targets":
			if err := root.Signed.AddKey(key, role); err != nil {
				t.Fatal(err)
			}
		}
	}
	f.root = signRole(t, root, f.keys["root"])
	f.rootID = policy.MetadataIdentity{Version: 1, Length: int64(len(f.root)), SHA256: policy.Digest(f.root)}
	f.name = policy.Digest([]byte(payload)) + "." + inventoryLogical
	return f
}

func signRole[M metadata.Roles](t *testing.T, r *metadata.Metadata[M], k releaseKey) []byte {
	t.Helper()
	if _, err := r.Sign(k.signer); err != nil {
		t.Fatal(err)
	}
	b, err := r.ToBytes(false)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

type record = map[string]any

// releaseRecords builds the frozen assignment + evidence records plus the signed
// custom metadata, matching contracts/artifact and the QA evidence schema.
func releaseRecords(version int64, name, image string) (record, record, policy.TargetCustom) {
	digest := policy.Digest([]byte(image))
	source := strings.Repeat("a", 40)
	const tag = "v0.1.0-dev.1"
	checks := []record{}
	for _, n := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		checks = append(checks, record{"name": n, "conclusion": "success"})
	}
	evidence := record{"schema": 1, "kind": "ci-evidence", "source": record{"repository": "m4teaaja/Motchi", "commit": source,
		"ref": "refs/tags/" + tag, "tag": record{"name": tag, "object": strings.Repeat("b", 40)}},
		"build":     record{"toolchainLockSha256": strings.Repeat("c", 64), "matchesLock": true, "invocations": []string{"owned QA fixture"}},
		"artifacts": []record{{"name": inventoryLogical, "kind": "standalone-runtime-exe", "platform": "windows-x64", "length": len(image), "sha256": digest}},
		"ci": record{"provider": "github-actions", "workflow": ".github/workflows/ci.yml", "runId": 1, "runAttempt": 1, "event": "push", "checks": checks,
			"gate": record{"name": "ci-gate", "conclusion": "success"}},
		"tests":             []record{{"id": "Q01", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable QA fixture", "artifactSha256": digest}, {"id": "Q12", "scope": "standalone-dev-windows-x64", "result": "PASS", "evidence": "disposable QA fixture", "artifactSha256": digest}},
		"channelAssignment": nil}
	assignment := record{"schema": 1, "kind": "channel-assignment", "environment": "test", "channel": "dev", "target": record{"name": name, "sha256": digest, "length": len(image)},
		"promotionOrdinal": 12, "sourceCommit": source, "tag": tag, "approvals": []record{{"role": "automation-dev", "reference": "qa:1"}},
		"signedRole": record{"role": "dev", "version": version}}
	custom := policy.TargetCustom{Schema: 1, Environment: policy.Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe", DisplayVersion: "0.1.0-dev.1", Platform: "windows-x64",
		RuntimeABI: policy.RuntimeABI{Major: 1}, Profiles: []string{"standalone-dev-windows-x64"}, Compatibility: policy.Compatibility{MinOSBuild: 22000}, Channel: policy.Dev, Promotion: 12, SourceCommit: source}
	return assignment, evidence, custom
}

// input builds the S07 ReleaseInput whose channel delegation authenticates both
// the runtime target and its `.assignment.json` companion (S07 pass B).
func (f *signedFixture) input(version int64) svc.ReleaseInput {
	t := f.t
	name := f.name
	a, e, c := releaseRecords(version, name, f.payload)
	evidence := []byte(jsonText(e))
	a["evidenceSha256"] = policy.Digest(evidence)
	assignment := []byte(jsonText(a))
	expires := time.Now().Add(time.Minute)
	parents, delegated := metadata.Targets(expires), metadata.Targets(expires)
	snapshot, stamp := metadata.Snapshot(expires), metadata.Timestamp(expires)
	parents.Signed.Version, delegated.Signed.Version = version, version
	snapshot.Signed.Version, stamp.Signed.Version = version, version
	parents.Signed.Delegations = &metadata.Delegations{Keys: make(map[string]*metadata.Key)}
	for _, role := range []string{"stable", "beta", "dev"} {
		k := f.keys[role].pub
		id, err := k.ID()
		if err != nil {
			t.Fatal(err)
		}
		parents.Signed.Delegations.Keys[id] = k
		parents.Signed.Delegations.Roles = append(parents.Signed.Delegations.Roles, metadata.DelegatedRole{Name: role, KeyIDs: []string{id}, Threshold: 1, Terminating: true, Paths: []string{role + "/*"}})
	}
	entry, err := metadata.TargetFile().FromBytes("dev/"+name, []byte(f.payload), "sha256")
	if err != nil {
		t.Fatal(err)
	}
	customRaw := json.RawMessage(jsonText(map[string]policy.TargetCustom{"motchi": c}))
	entry.Custom = &customRaw
	delegated.Signed.Targets["dev/"+name] = entry
	assignmentPath := "dev/" + name + ".assignment.json"
	assignmentEntry, err := metadata.TargetFile().FromBytes(assignmentPath, assignment, "sha256")
	if err != nil {
		t.Fatal(err)
	}
	applicabilityExpiry := time.Now().UTC().Truncate(time.Second).Add(time.Minute)
	assignmentCustom := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
		Environment: c.Environment, Channel: c.Channel,
		AssignmentTarget: policy.AssignmentTargetIdentity{Name: assignmentPath, SHA256: policy.Digest(assignment), Length: int64(len(assignment))},
		Target:           policy.TargetIdentity{Name: name, SHA256: policy.Digest([]byte(f.payload)), Length: int64(len(f.payload))},
		PromotionOrdinal: c.Promotion, SourceCommit: c.SourceCommit,
		EvidenceSHA256:         policy.Digest(evidence),
		SignedRole:             policy.SignedRole{Role: c.Channel, Version: version},
		ApplicabilityExpiresAt: applicabilityExpiry.Format("2006-01-02T15:04:05Z")}
	assignmentCustomRaw := json.RawMessage(jsonText(map[string]policy.AssignmentTargetCustom{"motchi": assignmentCustom}))
	assignmentEntry.Custom = &assignmentCustomRaw
	delegated.Signed.Targets[assignmentPath] = assignmentEntry
	channel := signRole(t, delegated, f.keys["dev"])
	top := signRole(t, parents, f.keys["targets"])
	link := func(raw []byte) *metadata.MetaFiles {
		hash := sha256.Sum256(raw)
		return &metadata.MetaFiles{Version: version, Length: int64(len(raw)), Hashes: metadata.Hashes{"sha256": hash[:]}}
	}
	snapshot.Signed.Meta["targets.json"] = link(top)
	snapshot.Signed.Meta["dev.json"] = link(channel)
	snap := signRole(t, snapshot, f.keys["snapshot"])
	stamp.Signed.Meta["snapshot.json"] = link(snap)
	b := tuf.Bundle{Root: f.root, Timestamp: signRole(t, stamp, f.keys["timestamp"]), Snapshot: snap, Targets: top, Channel: channel}
	return svc.ReleaseInput{Channel: svc.Dev, Name: name, TUF: b, Assignment: assignment, Evidence: evidence, Open: func(context.Context) (io.ReadCloser, error) {
		return io.NopCloser(strings.NewReader(f.payload)), nil
	}}
}

func jsonText(v any) string { b, _ := json.Marshal(v); return string(b) }
