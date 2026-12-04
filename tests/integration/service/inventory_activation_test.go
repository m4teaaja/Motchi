package service_test

import (
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	svc "github.com/m4teaaja/Motchi/service"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

const inventoryImage = "owned-binary"
const inventoryLogical = "motchi-standalone-windows-x64.exe"

type releaseKey struct {
	pub    *metadata.Key
	signer signature.Signer
}

type releaseFixture struct {
	payload string
	t       *testing.T
	keys    map[string]releaseKey
	root    []byte
	now     time.Time
}

func releaseMust(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func signRole[M metadata.Roles](t *testing.T, r *metadata.Metadata[M], k releaseKey) []byte {
	t.Helper()
	_, err := r.Sign(k.signer)
	releaseMust(t, err)
	b, err := r.ToBytes(false)
	releaseMust(t, err)
	return b
}

func newReleaseFixture(t *testing.T) *releaseFixture {
	return newReleaseFixtureAt(t, qaUTC)
}

func newReleaseFixtureAt(t *testing.T, now time.Time) *releaseFixture {
	f := &releaseFixture{t: t, payload: inventoryImage, keys: make(map[string]releaseKey), now: now.UTC()}
	root := metadata.Root(f.now.Add(time.Hour))
	for _, role := range []string{"root", "timestamp", "snapshot", "targets", "stable", "beta", "dev"} {
		pub, priv, err := ed25519.GenerateKey(rand.Reader)
		releaseMust(t, err)
		key, err := metadata.KeyFromPublicKey(pub)
		releaseMust(t, err)
		signer, err := signature.LoadSigner(priv, crypto.Hash(0))
		releaseMust(t, err)
		f.keys[role] = releaseKey{key, signer}
		switch role {
		case "root", "timestamp", "snapshot", "targets":
			releaseMust(t, root.Signed.AddKey(key, role))
		}
	}
	f.root = signRole(t, root, f.keys["root"])
	return f
}

func (f *releaseFixture) inventory(h *authTest, hostEdit func(*policy.Host)) *svc.SignedInventory {
	host := policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}
	if hostEdit != nil {
		hostEdit(&host)
	}
	i, err := svc.NewSignedInventory(host, policy.MetadataIdentity{Version: 1, Length: int64(len(f.root)), SHA256: policy.Digest(f.root)},
		func() time.Time { utc, _ := h.clock.now(); return utc }, h.repo.audit)
	releaseMust(f.t, err)
	return i
}

type record = map[string]any

func releaseRecords(channelVersion, promotion int64, name, image string) (record, record, policy.TargetCustom) {
	digest := policy.Digest([]byte(image))
	source := strings.Repeat("a", 40)
	const tag = "v0.1.0-dev.1"
	checks := []record{}
	for _, name := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		checks = append(checks, record{"name": name, "conclusion": "success"})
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
		"promotionOrdinal": promotion, "sourceCommit": source, "tag": tag, "approvals": []record{{"role": "automation-dev", "reference": "qa:1"}},
		"signedRole": record{"role": "dev", "version": channelVersion}}
	custom := policy.TargetCustom{Schema: 1, Environment: policy.Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe", DisplayVersion: "0.1.0-dev.1", Platform: "windows-x64",
		RuntimeABI: policy.RuntimeABI{Major: 1}, Profiles: []string{"standalone-dev-windows-x64"}, Compatibility: policy.Compatibility{MinOSBuild: 22000}, Channel: policy.Dev, Promotion: promotion, SourceCommit: source}
	return assignment, evidence, custom
}

func (f *releaseFixture) input(version int64, change string) svc.ReleaseInput {
	return f.inputAtPromotion(version, 1, 12, change)
}

func (f *releaseFixture) inputAtPromotion(version, channelVersion, promotion int64, change string) svc.ReleaseInput {
	t := f.t
	name := policy.Digest([]byte(f.payload)) + "." + inventoryLogical
	a, e, c := releaseRecords(channelVersion, promotion, name, f.payload)
	tag := e["source"].(record)["tag"].(record)
	target := a["target"].(record)
	payload := f.payload
	switch change {
	case "evidence-source":
		e["source"].(record)["commit"] = strings.Repeat("d", 40)
	case "evidence-tag-name":
		tag["name"] = "v0.1.0-dev.2"
	case "evidence-tag-malformed-object":
		tag["object"] = "refs/tags/v0.1.0-dev.1"
	case "evidence-tag-missing":
		e["source"].(record)["tag"] = nil
	case "untagged":
		e["source"].(record)["tag"], a["tag"] = nil, nil
	case "evidence-artifact":
		e["artifacts"].([]record)[0]["sha256"] = strings.Repeat("e", 64)
	case "evidence-platform":
		e["artifacts"].([]record)[0]["platform"] = "linux-x64"
	case "evidence":
		e["ci"].(record)["gate"].(record)["conclusion"] = "failure"
	case "profile":
		c.Profiles = []string{"unsupported"}
	case "environment":
		a["environment"] = "staging"
	case "channel":
		a["channel"] = "beta"
	case "ordinal":
		a["promotionOrdinal"] = 13
	case "delegated-version":
		a["signedRole"].(record)["version"] = version + 1
	case "target-name":
		target["name"] = policy.Digest([]byte(payload)) + ".other.exe"
	case "assignment-digest":
		target["sha256"] = strings.Repeat("f", 64)
	case "assignment-length":
		target["length"] = 11
	case "source":
		a["sourceCommit"] = strings.Repeat("b", 40)
	case "digest":
		payload = "fake--binary"
	case "length":
		payload = payload[:5]
	case "mutated":
		payload = "X" + payload[1:]
	}
	evidence := []byte(jsonText(e))
	a["evidenceSha256"] = policy.Digest(evidence)
	if change == "evidence-tag-object" {
		tag["object"] = strings.Repeat("d", 40)
		evidence = []byte(jsonText(e))
	}
	if change == "evidence-digest" {
		a["evidenceSha256"] = strings.Repeat("0", 64)
	}
	assignment := []byte(jsonText(a))
	expires := f.now.Add(time.Minute)
	parents, delegated := metadata.Targets(expires), metadata.Targets(expires)
	snapshot, stamp := metadata.Snapshot(expires), metadata.Timestamp(expires)
	parents.Signed.Version, delegated.Signed.Version = version, channelVersion
	snapshot.Signed.Version, stamp.Signed.Version = version, version
	parents.Signed.Delegations = &metadata.Delegations{Keys: make(map[string]*metadata.Key)}
	for _, role := range []string{"stable", "beta", "dev"} {
		k := f.keys[role].pub
		id, err := k.ID()
		releaseMust(t, err)
		parents.Signed.Delegations.Keys[id] = k
		parents.Signed.Delegations.Roles = append(parents.Signed.Delegations.Roles, metadata.DelegatedRole{Name: role, KeyIDs: []string{id}, Threshold: 1, Terminating: true, Paths: []string{role + "/*"}})
	}
	entry, err := metadata.TargetFile().FromBytes("dev/"+name, []byte(f.payload), "sha256")
	releaseMust(t, err)
	custom := json.RawMessage(jsonText(map[string]policy.TargetCustom{"motchi": c}))
	entry.Custom = &custom
	delegated.Signed.Targets["dev/"+name] = entry
	if change != "assignment" {
		assignmentPath := "dev/" + name + ".assignment.json"
		entry, err := metadata.TargetFile().FromBytes(assignmentPath, assignment, "sha256")
		releaseMust(t, err)
		descriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
			Environment: c.Environment, Channel: c.Channel,
			AssignmentTarget: policy.AssignmentTargetIdentity{Name: assignmentPath, SHA256: policy.Digest(assignment), Length: int64(len(assignment))},
			Target:           policy.TargetIdentity{Name: name, SHA256: policy.Digest([]byte(f.payload)), Length: int64(len(f.payload))},
			PromotionOrdinal: c.Promotion, SourceCommit: c.SourceCommit,
			EvidenceSHA256:         a["evidenceSha256"].(string),
			SignedRole:             policy.SignedRole{Role: c.Channel, Version: channelVersion},
			ApplicabilityExpiresAt: expires.UTC().Format("2006-01-02T15:04:05Z")}
		descriptorRaw := json.RawMessage(jsonText(map[string]policy.AssignmentTargetCustom{"motchi": descriptor}))
		entry.Custom = &descriptorRaw
		delegated.Signed.Targets[assignmentPath] = entry
	}
	channel := signRole(t, delegated, f.keys["dev"])
	top := signRole(t, parents, f.keys["targets"])
	link := func(raw []byte, roleVersion int64) *metadata.MetaFiles {
		hash := sha256.Sum256(raw)
		return &metadata.MetaFiles{Version: roleVersion, Length: int64(len(raw)), Hashes: metadata.Hashes{"sha256": hash[:]}}
	}
	snapshot.Signed.Meta["targets.json"] = link(top, version)
	snapshot.Signed.Meta["dev.json"] = link(channel, channelVersion)
	snap := signRole(t, snapshot, f.keys["snapshot"])
	stamp.Signed.Meta["snapshot.json"] = link(snap, version)
	b := tuf.Bundle{Root: f.root, Timestamp: signRole(t, stamp, f.keys["timestamp"]), Snapshot: snap, Targets: top, Channel: channel}
	if change == "request-key" {
		name = policy.Digest([]byte(f.payload)) + ".other.exe"
	}
	return svc.ReleaseInput{Channel: svc.Dev, Name: name, TUF: b, Assignment: assignment, Evidence: evidence, Open: func(context.Context) (io.ReadCloser, error) {
		return io.NopCloser(strings.NewReader(payload)), nil
	}}
}

func (f *releaseFixture) activate(h *authTest, change string) (*svc.SignedInventory, svc.ReleaseInput) {
	i := f.inventory(h, nil)
	in := f.input(1, change)
	releaseMust(f.t, i.Activate(f.t.Context(), []svc.ReleaseInput{in}))
	h.server.Inventory = i
	return i, in
}

func releasePath(in svc.ReleaseInput) string { return "/v1/releases/targets/" + in.Name }

func onSecondMembership(h *authTest, event func()) {
	calls := 0
	h.discord.check = func(context.Context, string) error {
		calls++
		if calls == 2 {
			h.discord.check = nil
			event()
		}
		return nil
	}
}

type responseHook struct {
	*httptest.ResponseRecorder
	write func([]byte) (int, error)
}

func (w responseHook) Write(b []byte) (int, error) { return w.write(b) }

func observeArtifact(h *authTest, path, token string, hook func(*httptest.ResponseRecorder, []byte) (int, error)) (w *httptest.ResponseRecorder, aborted bool) {
	r, w := h.req("GET", path, "", "", v2Authorization(token))
	out := http.ResponseWriter(w)
	if hook != nil {
		out = responseHook{w, func(p []byte) (int, error) { return hook(w, p) }}
	}
	defer func() {
		if v := recover(); v != nil {
			if v != http.ErrAbortHandler {
				panic(v)
			}
			aborted = true
		}
	}()
	h.server.QAHandler().ServeHTTP(out, r)
	return w, false
}

func TestV2InventoryGoldenReplay(t *testing.T) {
	gold := loadBrowserGolden[struct {
		Inventory []struct {
			Name, Change  string
			Status, Bytes int
			Aborted       bool
		}
	}](t, "policy")
	for _, v := range gold.Inventory {
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			token := h.issueSession(false, "new").AccessToken
			f := newReleaseFixture(t)
			i := f.inventory(h, nil)
			h.server.Inventory = i
			in := f.input(1, v.Change)
			path := releasePath(in)
			var hook func(*httptest.ResponseRecorder, []byte) (int, error)
			switch v.Change {
			case "identity", "replace-path":
				file := filepath.Join(t.TempDir(), "source")
				releaseMust(t, os.WriteFile(file, []byte(inventoryImage), 0600))
				opener, err := svc.SelectReleaseFile(file)
				releaseMust(t, err)
				in.Open = opener
				if v.Change == "replace-path" {
					releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{in}))
				}
				releaseMust(t, os.Rename(file, file+".old"))
				other := inventoryImage
				if v.Change == "replace-path" {
					other = "wrong-binary"
				}
				releaseMust(t, os.WriteFile(file, []byte(other), 0600))
				if v.Change == "identity" && i.Activate(t.Context(), []svc.ReleaseInput{in}) != svc.ErrUnavailable {
					t.Fatal("same-byte file identity substitution was accepted")
				}
			default:
				err := i.Activate(t.Context(), []svc.ReleaseInput{in})
				switch v.Change {
				case "", "snapshot", "grant", "bearer", "stream", "truncate-stream", "stream-swap", "spool-missing", "untagged",
					"qualified-no-spool", "qualified-grant", "qualified-snapshot", "qualified-bearer":
					releaseMust(t, err)
				default:
					if err != svc.ErrUnavailable {
						t.Fatalf("activation accepted %s: %v", v.Change, err)
					}
				}
			}
			h.server.Config.QAStreamBoundInventory = strings.HasPrefix(v.Change, "qualified-")
			if h.server.Config.QAStreamBoundInventory {
				h.server.Config.SpoolDirectory = filepath.Join(t.TempDir(), "missing")
			}
			switch v.Change {

			case "spool-missing":
				h.server.Config.SpoolDirectory = filepath.Join(t.TempDir(), "missing")
			case "snapshot", "qualified-snapshot":
				next := f.input(2, "")
				onSecondMembership(h, func() { releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{next})) })
			case "grant", "qualified-grant":
				h.repo.beforeV2Guard = func() {
					h.repo.beforeV2Guard = nil
					h.discord.roles[qaAccount] = []string{"1"}
					checkV2Wire(t, h.protected("GET", qaMe, "", token), 200, "", 0)
				}
			case "bearer", "qualified-bearer":
				onSecondMembership(h, func() { checkV2Wire(t, h.protected("DELETE", qaCurrent, "", token), 204, "", 0) })
			case "stream", "truncate-stream", "stream-swap":
				hook = func(w *httptest.ResponseRecorder, b []byte) (int, error) {
					if v.Change == "stream-swap" {
						return 0, io.ErrClosedPipe
					}
					n, _ := w.Write(b[:5])
					if v.Change == "truncate-stream" {
						return n, nil
					}
					return n, io.ErrClosedPipe
				}
			}
			w, aborted := observeArtifact(h, path, token, hook)
			if w.Code != v.Status || aborted != v.Aborted {
				t.Fatalf("got status %d, aborted %v, want %d, %v: %s", w.Code, aborted, v.Status, v.Aborted, w.Body)
			}
			if w.Code == 200 {
				if w.Header().Get("Content-Length") != "12" || w.Body.String() != inventoryImage[:v.Bytes] {
					t.Fatalf("response length or bytes: %q %+v", w.Body.String(), w.Header())
				}
			} else if v.Bytes != 0 || w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), inventoryImage) {
				t.Fatal("denial leaked artifact length or bytes")
			}
		})
	}
}

func TestBoundInventoryFileMutationDuringResponse(t *testing.T) {
	for _, mode := range []struct {
		name   string
		direct bool
	}{{"spooled", false}, {"direct", true}} {
		for _, change := range []string{"truncate", "rewrite", "replace", "same-bytes-swap"} {
			t.Run(mode.name+"/"+change, func(t *testing.T) {
				h := newAuthTest(t)
				token := h.issueSession(false, "new").AccessToken
				f := newReleaseFixture(t)
				f.payload = strings.Repeat(inventoryImage, 8192)
				i := f.inventory(h, nil)
				h.server.Inventory = i
				h.server.Config.QAStreamBoundInventory = mode.direct
				in := f.input(1, "")
				file := filepath.Join(t.TempDir(), "source")
				releaseMust(t, os.WriteFile(file, []byte(f.payload), 0600))
				open, err := svc.SelectReleaseFile(file)
				releaseMust(t, err)
				opens := 0
				in.Open = func(ctx context.Context) (io.ReadCloser, error) { opens++; return open(ctx) }
				releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{in}))
				writes := 0
				w, aborted := observeArtifact(h, releasePath(in), token, func(w *httptest.ResponseRecorder, p []byte) (int, error) {
					if w.Code != 200 {
						t.Fatal("body bytes preceded header commitment")
					}
					writes++
					n, err := w.Write(p)
					if writes == 1 {
						switch change {
						case "truncate":
							releaseMust(t, os.Truncate(file, 0))
						case "rewrite":
							releaseMust(t, os.WriteFile(file, []byte(strings.Repeat("x", len(f.payload))), 0600))
						case "replace", "same-bytes-swap":
							releaseMust(t, os.Rename(file, file+".old"))
							replacement := f.payload
							if change == "replace" {
								replacement = "substitute"
							}
							releaseMust(t, os.WriteFile(file, []byte(replacement), 0600))
						}
					}
					return n, err
				})
				if aborted || w.Code != 200 || w.Body.String() != f.payload || opens != 1 || writes < 2 {
					t.Fatalf("response escaped activation custody: %d %v bytes=%d opens=%d writes=%d", w.Code, aborted, w.Body.Len(), opens, writes)
				}
			})
		}
	}
}

func TestV2RejectsIdenticalBytesFromUnsignedInventory(t *testing.T) {
	h := newAuthTest(t)
	token := h.issueSession(false, "new").AccessToken
	legacy := &inventory{channel: svc.Dev}
	legacy.makeBlob(inventoryImage)
	h.server.Inventory = legacy
	h.server.Config.QAStreamBoundInventory = true
	w := h.protected("GET", "/v1/releases/targets/"+legacy.blob.SHA256+"."+inventoryLogical, "", token)
	checkV2Wire(t, w, 503, "not_ready", 602)
	if w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), inventoryImage) {
		t.Fatal("unsigned inventory exposed artifact bytes")
	}
}

func TestSignedInventoryActivationRollbackPreservesSnapshot(t *testing.T) {
	h := newAuthTest(t)
	token := h.issueSession(false, "new").AccessToken
	f := newReleaseFixture(t)
	i, current := f.activate(h, "")
	before := h.repo.audit.Image()
	h.repo.audit.SetUnavailable(true)
	next := f.input(2, "")
	if err := i.Activate(t.Context(), []svc.ReleaseInput{next}); err != svc.ErrUnavailable {
		t.Fatalf("activation escaped audit outage: %v", err)
	}
	if err := i.Activate(t.Context(), []svc.ReleaseInput{f.input(2, "assignment")}); err != svc.ErrUnavailable {
		t.Fatalf("unaudited invalid activation wrapped or succeeded: %v", err)
	}
	h.repo.audit.Flush()
	denials, err := h.repo.denialJournal.Entries()
	releaseMust(t, err)
	if len(denials) != 1 || denials[0].Action != "release.activate" || denials[0].Outcome != "deny" || h.repo.audit.Image().Head != before.Head {
		t.Fatal("failed activation lost its denial or advanced the primary ledger")
	}
	w := h.protected("GET", releasePath(current), "", token)
	checkV2Wire(t, w, 200, "", 0)
	if w.Body.String() != inventoryImage {
		t.Fatal("old snapshot stopped serving its verified bytes")
	}
	w = h.protected("GET", "/v1/releases/metadata/2.dev.json", "", token)
	checkV2Wire(t, w, 404, "not_found", 603)
}

func TestPreviouslyAcceptedArtifactRequiresHigherPromotionOrdinal(t *testing.T) {
	h := newAuthTest(t)
	token := h.issueSession(false, "new").AccessToken
	f := newReleaseFixture(t)
	i := f.inventory(h, nil)
	h.server.Inventory = i

	previousBytes := "previously accepted fixture"
	f.payload = previousBytes
	previous := f.inputAtPromotion(1, 1, 12, "")
	releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{previous}))

	currentBytes := "newer current fixture"
	f.payload = currentBytes
	current := f.inputAtPromotion(2, 2, 13, "")
	releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{current}))

	f.payload = previousBytes
	lower := f.inputAtPromotion(3, 3, 12, "")
	beforeDeniedPromotion := h.repo.audit.Image()
	if err := i.Activate(t.Context(), []svc.ReleaseInput{lower}); err != svc.ErrUnavailable {
		t.Fatalf("previous artifact returned at its old ordinal: %v", err)
	}
	afterDeniedPromotion := h.repo.audit.Image()
	if len(afterDeniedPromotion.Records) != len(beforeDeniedPromotion.Records)+1 {
		t.Fatalf("old-ordinal rejection appended %d audit events, want exactly one", len(afterDeniedPromotion.Records)-len(beforeDeniedPromotion.Records))
	}
	denial := afterDeniedPromotion.Records[len(afterDeniedPromotion.Records)-1].DiscordAudit
	if denial.Action != "release.activate" || denial.Outcome != "deny" || denial.Reason != "verification_failed" ||
		len(denial.RequestID) != 32 || strings.Trim(denial.RequestID, "0123456789abcdef") != "" {
		t.Fatalf("old-ordinal rejection lacks its immediate verification_failed audit event and request ID: %+v", denial)
	}
	w := h.protected("GET", releasePath(current), "", token)
	checkV2Wire(t, w, 200, "", 0)
	if w.Body.String() != currentBytes {
		t.Fatal("rejected rollback replaced the active signed snapshot")
	}

	repromoted := f.inputAtPromotion(4, 4, 14, "")
	releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{repromoted}))
	w = h.protected("GET", releasePath(repromoted), "", token)
	checkV2Wire(t, w, 200, "", 0)
	if w.Body.String() != previousBytes {
		t.Fatal("higher approved ordinal did not restore the previously accepted artifact")
	}

	approvedPromotion := false
	for _, record := range h.repo.audit.Image().Records {
		event := record.DiscordAudit
		if event.Action != "release.activate" {
			continue
		}
		approvedPromotion = approvedPromotion || event.Outcome == "allow" && event.Reason == "signed_promotion" &&
			event.Release[2].Ordinal == 14 && event.Release[2].TargetSHA256 == policy.Digest([]byte(previousBytes))
	}
	if !approvedPromotion {
		t.Fatal("higher-ordinal re-promotion was not audited with the accepted artifact bytes")
	}
}

func TestV2AuditsKnownTargetGrantDenialDuringOutage(t *testing.T) {
	h := newAuthTest(t)
	h.discord.roles[qaAccount] = []string{"1"}
	token := h.issueSession(false, "new").AccessToken
	_, in := newReleaseFixture(t).activate(h, "")
	h.repo.audit.SetUnavailable(true)
	w := h.protected("GET", releasePath(in), "", token)
	checkV2Wire(t, w, 503, "not_ready", 602)
	h.repo.audit.Flush()
	denials, err := h.repo.denialJournal.Entries()
	releaseMust(t, err)
	if len(denials) != 1 || denials[0].Action != "delivery.authorization" || denials[0].Reason != "current_grant" ||
		w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), inventoryImage) {
		t.Fatal("target denial lost mandatory evidence or sent artifact data")
	}
}

func TestSignedInventoryRechecksExpiryAtResponseStart(t *testing.T) {
	h := newAuthTest(t)
	token := h.issueSession(false, "new").AccessToken
	_, in := newReleaseFixture(t).activate(h, "")
	onSecondMembership(h, func() { n := 60; h.clock.set(&n, &n) })
	w := h.protected("GET", releasePath(in), "", token)
	checkV2Wire(t, w, 503, "not_ready", 602)
	if w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), inventoryImage) {
		t.Fatal("expired snapshot leaked artifact data")
	}
}

func TestV1SignedInventoryRechecksExpiryAfterFinalSessionLookup(t *testing.T) {
	h := newAuthTest(t)
	f := setup(t)
	f.provider.roles["discord-user-1"] = []string{"developer-role"}
	session := f.login(t, false)
	i, in := newReleaseFixture(t).activate(h, "")
	if i == nil {
		t.Fatal("signed inventory was not activated")
	}
	h.server.Identity = f.identity
	var sessions atomic.Int32
	f.repository.sessionHook = func() {
		// V1 delivery performs two lookups during admission, one in the final
		// entitlement check, then its last session lookup inside WithActive.
		if sessions.Add(1) == 4 {
			n, elapsed := 3600, 3600
			h.clock.set(&n, &elapsed)
		}
	}
	r := httptest.NewRequest(http.MethodGet, releasePath(in), nil)
	r.Header.Set("Authorization", "Bearer "+session.AccessToken)
	w := httptest.NewRecorder()
	h.server.FixtureHandler().ServeHTTP(w, r)
	if w.Code != http.StatusServiceUnavailable || strings.Contains(w.Body.String(), inventoryImage) {
		t.Fatalf("V1 delivery served expired signed bytes: status=%d body=%q", w.Code, w.Body.String())
	}
	if sessions.Load() != 4 {
		t.Fatalf("fixture did not advance time at final V1 lookup: session lookups=%d", sessions.Load())
	}
}

func TestSignedExpiryRecheckedWhileRepositoryGuardBlocked(t *testing.T) {
	h := newAuthTest(t)
	token := h.issueSession(false, "new").AccessToken
	_, in := newReleaseFixture(t).activate(h, "")
	entered := make(chan struct{})
	release := make(chan struct{})
	h.repo.beforeV2Guard = func() {
		close(entered)
		<-release
	}
	done := make(chan *httptest.ResponseRecorder, 1)
	go func() { done <- h.protected("GET", releasePath(in), "", token) }()
	select {
	case <-entered:
	case <-time.After(2 * time.Second):
		t.Fatal("repository guard was not reached")
	}
	// Expire the snapshot at equality while the repository guard is blocked.
	n := 60
	h.clock.set(&n, &n)
	close(release)
	w := <-done
	checkV2Wire(t, w, 503, "not_ready", 602)
	if w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), inventoryImage) {
		t.Fatal("expired snapshot leaked artifact data after a guarded wait")
	}
}

func TestIdenticalPromotedBytesUseTheBroadestSignedGrant(t *testing.T) {
	h := newAuthTest(t)
	h.discord.roles[qaAccount] = []string{"1"}
	token := h.issueSession(false, "new").AccessToken
	f := newReleaseFixture(t)
	dev := f.input(1, "")
	stable := dev
	stable.Channel = svc.Stable
	var a record
	releaseMust(t, json.Unmarshal(dev.Assignment, &a))
	a["channel"], a["promotionOrdinal"] = "stable", 13
	a["signedRole"].(record)["role"] = "stable"
	a["approvals"] = []record{{"role": "owner", "reference": "qa-owner-fixture:1"}}
	stable.Assignment = []byte(jsonText(a))
	delegated, err := metadata.Targets().FromBytes(dev.TUF.Channel)
	releaseMust(t, err)
	entry := delegated.Signed.Targets["dev/"+dev.Name]
	var custom map[string]policy.TargetCustom
	releaseMust(t, json.Unmarshal(*entry.Custom, &custom))
	c := custom["motchi"]
	c.Channel, c.Promotion = policy.Stable, 13
	custom["motchi"] = c
	raw := json.RawMessage(jsonText(custom))
	entry.Custom = &raw
	assignmentPath := "stable/" + stable.Name + ".assignment.json"
	descriptor, err := metadata.TargetFile().FromBytes(assignmentPath, stable.Assignment, "sha256")
	releaseMust(t, err)
	assignmentDescriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
		Environment: c.Environment, Channel: policy.Stable,
		AssignmentTarget: policy.AssignmentTargetIdentity{Name: assignmentPath, SHA256: policy.Digest(stable.Assignment), Length: int64(len(stable.Assignment))},
		Target:           policy.TargetIdentity{Name: stable.Name, SHA256: policy.Digest([]byte(f.payload)), Length: int64(len(f.payload))},
		PromotionOrdinal: c.Promotion, SourceCommit: c.SourceCommit,
		EvidenceSHA256:         a["evidenceSha256"].(string),
		SignedRole:             policy.SignedRole{Role: policy.Stable, Version: delegated.Signed.Version},
		ApplicabilityExpiresAt: qaUTC.Add(time.Minute).UTC().Format("2006-01-02T15:04:05Z")}
	assignmentDescriptorRaw := json.RawMessage(jsonText(map[string]policy.AssignmentTargetCustom{"motchi": assignmentDescriptor}))
	descriptor.Custom = &assignmentDescriptorRaw
	delegated.Signed.Targets = map[string]*metadata.TargetFiles{"stable/" + stable.Name: entry, assignmentPath: descriptor}
	delegated.Signatures = nil
	stable.TUF.Channel = signRole(t, delegated, f.keys["stable"])
	snapshot, err := metadata.Snapshot().FromBytes(dev.TUF.Snapshot)
	releaseMust(t, err)
	digest := sha256.Sum256(stable.TUF.Channel)
	snapshot.Signed.Meta["stable.json"] = &metadata.MetaFiles{Version: 1, Length: int64(len(stable.TUF.Channel)), Hashes: metadata.Hashes{"sha256": digest[:]}}
	snapshot.Signatures = nil
	dev.TUF.Snapshot = signRole(t, snapshot, f.keys["snapshot"])
	stable.TUF.Snapshot = dev.TUF.Snapshot
	stamp, err := metadata.Timestamp().FromBytes(dev.TUF.Timestamp)
	releaseMust(t, err)
	digest = sha256.Sum256(dev.TUF.Snapshot)
	stamp.Signed.Meta["snapshot.json"] = &metadata.MetaFiles{Version: 1, Length: int64(len(dev.TUF.Snapshot)), Hashes: metadata.Hashes{"sha256": digest[:]}}
	stamp.Signatures = nil
	dev.TUF.Timestamp = signRole(t, stamp, f.keys["timestamp"])
	stable.TUF.Timestamp = dev.TUF.Timestamp
	i := f.inventory(h, nil)
	releaseMust(t, i.Activate(t.Context(), []svc.ReleaseInput{dev, stable}))
	h.server.Inventory = i
	w := h.protected("GET", releasePath(stable), "", token)
	checkV2Wire(t, w, 200, "", 0)
	if w.Body.String() != inventoryImage {
		t.Fatal("promoted assignment served different bytes")
	}
	audit := h.repo.audit.Image()
	event := audit.Records[len(audit.Records)-1]
	if event.Release[0].Ordinal != 13 || event.Release[2].Ordinal != 12 {
		t.Fatal("one active assignment lacked audit provenance")
	}
}
