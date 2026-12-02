package service_test

import (
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	svc "github.com/m4teaaja/Motchi/service"
)

func writeInventoryObject(t *testing.T, root, path string, raw []byte) map[string]any {
	t.Helper()
	full := filepath.Join(root, filepath.FromSlash(path))
	if err := os.MkdirAll(filepath.Dir(full), 0700); err != nil {
		t.Fatal("create inventory fixture directory")
	}
	if err := os.WriteFile(full, raw, 0600); err != nil {
		t.Fatal("write inventory fixture")
	}
	return map[string]any{"path": path, "sha256": policy.Digest(raw), "length": len(raw)}
}

func makeInventoryFixture(t *testing.T) (string, string, []byte, policy.Host, policy.MetadataIdentity, svc.ReleaseInput) {
	return makeInventoryFixtureAt(t, qaUTC)
}

func makeInventoryFixtureAt(t *testing.T, now time.Time) (string, string, []byte, policy.Host, policy.MetadataIdentity, svc.ReleaseInput) {
	t.Helper()
	fixture := newReleaseFixtureAt(t, now)
	input := fixture.input(1, "")
	var target []byte
	r, err := input.Open(t.Context())
	if err != nil {
		t.Fatal("open signed target fixture")
	}
	target, err = io.ReadAll(r)
	_ = r.Close()
	if err != nil {
		t.Fatal("read signed target fixture")
	}
	root := t.TempDir()
	records := map[string]map[string]any{
		"root":       writeInventoryObject(t, root, "root.json", input.TUF.Root),
		"timestamp":  writeInventoryObject(t, root, "metadata/timestamp.json", input.TUF.Timestamp),
		"snapshot":   writeInventoryObject(t, root, "metadata/1.snapshot.json", input.TUF.Snapshot),
		"targets":    writeInventoryObject(t, root, "metadata/1.targets.json", input.TUF.Targets),
		"channel":    writeInventoryObject(t, root, "metadata/1.dev.json", input.TUF.Channel),
		"target":     writeInventoryObject(t, root, "targets/"+input.Name, target),
		"assignment": writeInventoryObject(t, root, "assignments/dev/"+input.Name+".assignment.json", input.Assignment),
		"evidence":   writeInventoryObject(t, root, "evidence/"+policy.Digest(input.Evidence)+".json", input.Evidence),
	}
	index := map[string]any{
		"schema": 1, "kind": "motchi-qa-release-inventory", "environment": "test", "authoredAt": now.UTC().Format(time.RFC3339),
		"profile": "standalone-dev-windows-x64", "osBuild": 22631, "abiMajor": 1, "abiMinor": 0,
		"versions": map[string]any{"timestamp": 1, "snapshot": 1, "targets": 1},
		"root":     records["root"], "timestamp": records["timestamp"], "snapshot": records["snapshot"], "targets": records["targets"],
		"channels": []any{map[string]any{
			"channel": "dev", "roleVersion": 1, "promotionOrdinal": 12, "channelMetadata": records["channel"],
			"target": records["target"], "assignment": records["assignment"], "evidence": records["evidence"],
			"metadata": map[string]any{"root": "root.json", "timestamp": "metadata/timestamp.json", "snapshot": "metadata/1.snapshot.json",
				"targets": "metadata/1.targets.json", "channel": "metadata/1.dev.json"},
		}},
	}
	raw, err := json.Marshal(index)
	if err != nil {
		t.Fatal("marshal inventory index")
	}
	if err := os.WriteFile(filepath.Join(root, "inventory-v1.json"), raw, 0600); err != nil {
		t.Fatal("write inventory index")
	}
	host := policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}
	rootIdentity := policy.MetadataIdentity{Version: 1, SHA256: policy.Digest(input.TUF.Root), Length: int64(len(input.TUF.Root))}
	return root, svc.HashReleaseIndex(raw), target, host, rootIdentity, input
}

func TestPinnedInventoryV1LoaderVerifiesExportAndReleaseBeforeActivation(t *testing.T) {
	dir, pin, target, wantHost, wantRoot, _ := makeInventoryFixture(t)
	inputs, host, rootIdentity, err := svc.LoadPinnedReleaseInventory(dir, pin, "test")
	if err != nil || len(inputs) != 1 || host != wantHost || rootIdentity != wantRoot {
		t.Fatalf("pinned inventory failed to load: inputs=%d host=%+v root=%+v err=%v", len(inputs), host, rootIdentity, err)
	}
	got, err := inputs[0].Open(t.Context())
	if err != nil {
		t.Fatal("open exact indexed target")
	}
	data, err := io.ReadAll(got)
	_ = got.Close()
	if err != nil || string(data) != string(target) {
		t.Fatal("loader did not bind the exact target bytes")
	}
	audit := svc.NewMemoryAudit(32, svc.NewMemoryDenialJournal(32))
	inventory, err := svc.NewSignedInventory(host, rootIdentity, func() time.Time { return qaUTC }, audit)
	if err != nil || inventory.Activate(t.Context(), inputs) != nil {
		t.Fatal("indexed signed inventory did not pass the existing TUF and evidence verifier")
	}
	if _, _, _, err := svc.LoadPinnedReleaseInventory(dir, pin, "development"); err == nil {
		t.Fatal("test export accepted in the local-development environment")
	}

	changed := filepath.Join(dir, "targets", inputs[0].Name)
	if err := os.WriteFile(changed, []byte("changed"), 0600); err != nil {
		t.Fatal("mutate indexed target fixture")
	}
	if _, _, _, err := svc.LoadPinnedReleaseInventory(dir, pin, "test"); err == nil {
		t.Fatal("loader accepted changed target bytes under the pinned index")
	}
}

func TestPinnedInventoryRejectsChangedIndexAndUnindexedFiles(t *testing.T) {
	dir, pin, _, _, _, _ := makeInventoryFixture(t)
	indexPath := filepath.Join(dir, "inventory-v1.json")
	raw, err := os.ReadFile(indexPath)
	if err != nil {
		t.Fatal("read inventory index")
	}
	if err := os.WriteFile(indexPath, append(raw, ' '), 0600); err != nil {
		t.Fatal("change inventory index")
	}
	if _, _, _, err := svc.LoadPinnedReleaseInventory(dir, pin, "test"); err == nil {
		t.Fatal("loader accepted an index that differs from the operator pin")
	}

	dir, pin, _, _, _, _ = makeInventoryFixture(t)
	if err := os.WriteFile(filepath.Join(dir, "unindexed.bin"), []byte("unindexed"), 0600); err != nil {
		t.Fatal("add unindexed fixture file")
	}
	if _, _, _, err := svc.LoadPinnedReleaseInventory(dir, pin, "test"); err == nil {
		t.Fatal("loader accepted an unindexed export file")
	}
}
