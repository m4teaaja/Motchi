package native_tuf_test

import (
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/secure-systems-lab/go-securesystemslib/cjson"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

const aggregateThreshold = 2

var aggregateNow = time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)

type aggregateKey struct {
	key     *metadata.Key
	id      string
	signer  signature.Signer
	private ed25519.PrivateKey
}

type aggregateKeyring map[string][]aggregateKey

func aggregateKeys(t *testing.T, count int) []aggregateKey {
	t.Helper()
	keys := make([]aggregateKey, count)
	for i := range keys {
		pub, private, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		key, err := metadata.KeyFromPublicKey(pub)
		if err != nil {
			t.Fatal(err)
		}
		id, err := key.ID()
		if err != nil {
			t.Fatal(err)
		}
		signer, err := signature.LoadSigner(private, crypto.Hash(0))
		if err != nil {
			t.Fatal(err)
		}
		keys[i] = aggregateKey{key: key, id: id, signer: signer, private: private}
	}
	return keys
}

func aggregateKeyringFor(t *testing.T) aggregateKeyring {
	return aggregateKeyringForCount(t, 3)
}

func aggregateKeyringForCount(t *testing.T, count int) aggregateKeyring {
	t.Helper()
	return aggregateKeyring{
		"root": aggregateKeys(t, count), "timestamp": aggregateKeys(t, count),
		"snapshot": aggregateKeys(t, count), "targets": aggregateKeys(t, count),
		"stable": aggregateKeys(t, count), "beta": aggregateKeys(t, count), "dev": aggregateKeys(t, count),
	}
}

func encodeAggregate[M metadata.Roles](t *testing.T, doc *metadata.Metadata[M], signers ...aggregateKey) []byte {
	t.Helper()
	for _, key := range signers {
		if _, err := doc.Sign(key.signer); err != nil {
			t.Fatal(err)
		}
	}
	raw, err := doc.ToBytes(false)
	if err != nil {
		t.Fatal(err)
	}
	return raw
}

func invalidateAggregateSignatures(t *testing.T, raw []byte, keys ...aggregateKey) []byte {
	t.Helper()
	var envelope map[string]json.RawMessage
	if err := json.Unmarshal(raw, &envelope); err != nil {
		t.Fatal(err)
	}
	var signatures []struct {
		KeyID string `json:"keyid"`
		Sig   string `json:"sig"`
	}
	if err := json.Unmarshal(envelope["signatures"], &signatures); err != nil {
		t.Fatal(err)
	}
	wrong := make(map[string]string, len(keys))
	for _, key := range keys {
		wrong[key.id] = hex.EncodeToString(ed25519.Sign(key.private,
			[]byte("deliberately wrong TUF signed message")))
	}
	changed := 0
	for i := range signatures {
		if sig, ok := wrong[signatures[i].KeyID]; ok {
			signatures[i].Sig = sig
			changed++
		}
	}
	if changed != len(keys) {
		t.Fatalf("invalidated %d signatures, want %d", changed, len(keys))
	}
	encoded, err := json.Marshal(signatures)
	if err != nil {
		t.Fatal(err)
	}
	envelope["signatures"] = encoded
	result, err := json.Marshal(envelope)
	if err != nil {
		t.Fatal(err)
	}
	return result
}

func aggregateRoot(t *testing.T, keys aggregateKeyring, rootKeys, signers []aggregateKey, version int64,
	invalidSigners ...aggregateKey) []byte {
	t.Helper()
	root := metadata.Root(aggregateNow.Add(48 * time.Hour))
	root.Signed.Version = version
	for _, role := range metadata.TOP_LEVEL_ROLE_NAMES {
		roleKeys := keys[role]
		if role == "root" {
			roleKeys = rootKeys
		}
		for _, key := range roleKeys {
			if err := root.Signed.AddKey(key.key, role); err != nil {
				t.Fatal(err)
			}
		}
		root.Signed.Roles[role].Threshold = aggregateThreshold
	}
	raw := encodeAggregate(t, root, signers...)
	if len(invalidSigners) != 0 {
		raw = invalidateAggregateSignatures(t, raw, invalidSigners...)
	}
	return raw
}

func aggregateLink(raw []byte, version int64) *metadata.MetaFiles {
	digest := sha256.Sum256(raw)
	return &metadata.MetaFiles{Version: version, Length: int64(len(raw)),
		Hashes: metadata.Hashes{"sha256": digest[:]}}
}

type aggregateRotation struct {
	RootBefore []byte `json:"rootBefore"`
	Bundle     struct {
		Root []byte `json:"Root"`
	} `json:"bundle"`
}

type aggregateFinal struct {
	Bundle    tuf.Bundle  `json:"bundle"`
	Host      policy.Host `json:"host"`
	Requested string      `json:"requested"`
	Now       time.Time   `json:"now"`
}

type aggregateRequest struct {
	Enrolled  policy.MetadataIdentity `json:"enrolled"`
	Rotations []aggregateRotation     `json:"rotations"`
	Final     aggregateFinal          `json:"final"`
}

type aggregateResult struct {
	Accepted               bool                            `json:"accepted"`
	Stage                  string                          `json:"stage"`
	Error                  string                          `json:"error"`
	Phase                  string                          `json:"phase"`
	Activated              bool                            `json:"activated"`
	RequestBytesParsed     int                             `json:"requestBytesParsed"`
	MetadataBytesParsed    int                             `json:"metadataBytesParsed"`
	CanonicalBytesProduced int                             `json:"canonicalBytesProduced"`
	SignatureChecks        int                             `json:"signatureChecks"`
	SignedBytesChecked     int                             `json:"signedBytesChecked"`
	ChecksByPhase          map[string]int                  `json:"checksByPhase"`
	Target                 policy.TargetIdentity           `json:"target"`
	Assignment             policy.AssignmentTargetIdentity `json:"assignment"`
}

func aggregateIdentity(version int64, raw []byte) policy.MetadataIdentity {
	return policy.MetadataIdentity{Version: version, Length: int64(len(raw)), SHA256: policy.Digest(raw)}
}

func aggregateBundle(t *testing.T, keys aggregateKeyring, root []byte,
	devSigners []aggregateKey, lateThreshold ...int) (tuf.Bundle, string, policy.AssignmentTargetIdentity) {
	t.Helper()
	late := len(lateThreshold) != 0 && lateThreshold[0] > 0
	invalidCount := 1
	if len(lateThreshold) > 1 {
		invalidCount = lateThreshold[1]
	}
	const version int64 = 1
	expires := aggregateNow.Add(time.Hour)
	bundle := tuf.Bundle{Root: root}
	payload := []byte("owned synthetic aggregate verification target")
	name := policy.Digest(payload) + ".motchi-standalone-windows-x64.exe"
	entry, err := metadata.TargetFile().FromBytes("dev/"+name, payload, "sha256")
	if err != nil {
		t.Fatal(err)
	}
	targetCustom := policy.TargetCustom{Schema: 1, Environment: policy.Test, Product: "motchi",
		ArtifactKind: "standalone-runtime-exe", DisplayVersion: "1.0.0",
		Platform: "windows-x64", RuntimeABI: policy.RuntimeABI{Major: 1},
		Profiles:      []string{"standalone-dev-windows-x64"},
		Compatibility: policy.Compatibility{MinOSBuild: 22000},
		Channel:       policy.Dev, Promotion: 1, SourceCommit: strings.Repeat("a", 40)}
	custom, err := json.Marshal(map[string]policy.TargetCustom{"motchi": targetCustom})
	if err != nil {
		t.Fatal(err)
	}
	customRaw := json.RawMessage(custom)
	entry.Custom = &customRaw
	assignmentPath := "dev/" + name + ".assignment.json"
	assignmentBody := []byte("disposable signed assignment fixture")
	assignmentEntry, err := metadata.TargetFile().FromBytes(assignmentPath, assignmentBody, "sha256")
	if err != nil {
		t.Fatal(err)
	}
	assignmentIdentity := policy.AssignmentTargetIdentity{Name: assignmentPath,
		SHA256: policy.Digest(assignmentBody), Length: int64(len(assignmentBody))}
	descriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
		Environment: policy.Test, Channel: policy.Dev, AssignmentTarget: assignmentIdentity,
		Target:           policy.TargetIdentity{Name: name, SHA256: policy.Digest(payload), Length: int64(len(payload))},
		PromotionOrdinal: 1, SourceCommit: targetCustom.SourceCommit,
		EvidenceSHA256:         policy.Digest([]byte("disposable evidence fixture")),
		SignedRole:             policy.SignedRole{Role: policy.Dev, Version: version},
		ApplicabilityExpiresAt: aggregateNow.Add(30 * time.Minute).Format("2006-01-02T15:04:05Z")}
	assignmentCustom, err := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": descriptor})
	if err != nil {
		t.Fatal(err)
	}
	assignmentCustomRaw := json.RawMessage(assignmentCustom)
	assignmentEntry.Custom = &assignmentCustomRaw

	top := metadata.Targets(expires)
	top.Signed.Version = version
	top.Signed.Delegations = &metadata.Delegations{Keys: map[string]*metadata.Key{}}
	snapshot := metadata.Snapshot(expires)
	for _, roleName := range []string{"stable", "beta", "dev"} {
		roleKeys := keys[roleName]
		ids := make([]string, 0, len(roleKeys))
		for _, key := range roleKeys {
			ids = append(ids, key.id)
			top.Signed.Delegations.Keys[key.id] = key.key
		}
		top.Signed.Delegations.Roles = append(top.Signed.Delegations.Roles, metadata.DelegatedRole{
			Name: roleName, KeyIDs: ids, Threshold: aggregateThreshold,
			Terminating: true, Paths: []string{roleName + "/*"},
		})
		channel := metadata.Targets(expires)
		channel.Signed.Version = version
		if roleName == "dev" {
			channel.Signed.Targets["dev/"+name] = entry
			channel.Signed.Targets[assignmentPath] = assignmentEntry
		}
		signers := roleKeys
		if roleName == "dev" && devSigners != nil {
			signers = devSigners
		}
		channelRaw := encodeAggregate(t, channel, signers...)
		if late && roleName == "dev" {
			channelRaw = invalidateAggregateSignatures(t, channelRaw, roleKeys[:invalidCount]...)
		}
		snapshot.Signed.Meta[roleName+".json"] = aggregateLink(channelRaw, version)
		if roleName == "dev" {
			bundle.Channel = channelRaw
		}
	}
	bundle.Targets = encodeAggregate(t, top, keys["targets"]...)
	if late {
		bundle.Targets = invalidateAggregateSignatures(t, bundle.Targets, keys["targets"][:invalidCount]...)
	}
	snapshot.Signed.Meta["targets.json"] = aggregateLink(bundle.Targets, version)
	bundle.Snapshot = encodeAggregate(t, snapshot, keys["snapshot"]...)
	if late {
		bundle.Snapshot = invalidateAggregateSignatures(t, bundle.Snapshot, keys["snapshot"][:invalidCount]...)
	}
	timestamp := metadata.Timestamp(expires)
	timestamp.Signed.Version = version
	timestamp.Signed.Meta["snapshot.json"] = aggregateLink(bundle.Snapshot, version)
	bundle.Timestamp = encodeAggregate(t, timestamp, keys["timestamp"]...)
	if late {
		bundle.Timestamp = invalidateAggregateSignatures(t, bundle.Timestamp, keys["timestamp"][:invalidCount]...)
	}
	return bundle, name, assignmentIdentity
}

func runAggregateNative(t *testing.T, exe string, input aggregateRequest) aggregateResult {
	t.Helper()
	raw, err := json.Marshal(input)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, "--aggregate-work")
	cmd.Dir = t.TempDir()
	cmd.Stdin = strings.NewReader(string(raw))
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("aggregate verifier failed: %v", err)
	}
	if len(out) > 1024*1024 {
		t.Fatal("aggregate verifier response exceeds 1 MiB")
	}
	var result aggregateResult
	decoder := json.NewDecoder(strings.NewReader(string(out)))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&result); err != nil {
		t.Fatal(err)
	}
	return result
}

func canonicalSignedBytes(t *testing.T, raw []byte) int {
	t.Helper()
	var envelope struct {
		Signed json.RawMessage `json:"signed"`
	}
	if err := json.Unmarshal(raw, &envelope); err != nil {
		t.Fatal(err)
	}
	var signed any
	if err := json.Unmarshal(envelope.Signed, &signed); err != nil {
		t.Fatal(err)
	}
	canonical, err := cjson.EncodeCanonical(signed)
	if err != nil {
		t.Fatal(err)
	}
	return len(canonical)
}

func assertGoSignatureFailure(t *testing.T, err error, phase string) {
	t.Helper()
	if err == nil || !errors.Is(err, tuf.ErrSignature) || !strings.Contains(err.Error(), "TUF "+phase+":") {
		t.Fatalf("Go oracle error = %v; want signature rejection in %s phase", err, phase)
	}
}

func assertGoMetadataFailure(t *testing.T, err error, phase string) {
	t.Helper()
	if err == nil || !errors.Is(err, tuf.ErrMetadata) || !strings.Contains(err.Error(), "TUF "+phase+":") {
		t.Fatalf("Go oracle error = %v; want metadata rejection in %s phase", err, phase)
	}
}

func TestAggregateAuthorizedSignatureWork(t *testing.T) {
	exe := os.Getenv("MOTCHI_NATIVE_TUF_AGGREGATE_EXE")
	if exe == "" {
		t.Skip("native aggregate work check NOT_RUN; executable not supplied")
	}
	if !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_TUF_AGGREGATE_EXE must be an absolute path")
	}
	info, err := os.Stat(exe)
	if err != nil || !info.Mode().IsRegular() {
		t.Fatalf("native aggregate executable is unavailable: %v", err)
	}
	exeBytes, err := os.ReadFile(exe)
	if err != nil {
		t.Fatal(err)
	}
	exeDigest := sha256.Sum256(exeBytes)

	keys := aggregateKeyringFor(t)
	root1 := aggregateRoot(t, keys, keys["root"], keys["root"][:aggregateThreshold], 1)
	root2Keys := aggregateKeys(t, 3)
	keys2 := aggregateKeyringFor(t)
	keys2["root"] = root2Keys
	root2 := aggregateRoot(t, keys2, root2Keys,
		append(append([]aggregateKey{}, keys["root"][:aggregateThreshold]...), root2Keys[:aggregateThreshold]...), 2)
	root3Keys := aggregateKeys(t, 3)
	keys3 := aggregateKeyringFor(t)
	keys3["root"] = root3Keys
	root3 := aggregateRoot(t, keys3, root3Keys,
		append(append([]aggregateKey{}, root2Keys[:aggregateThreshold]...), root3Keys[:aggregateThreshold]...), 3)
	bundle, name, assignmentIdentity := aggregateBundle(t, keys3, root3, nil)
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev,
		Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
	identity1 := aggregateIdentity(1, root1)
	identity2, err := tuf.VerifyRotation(identity1, root1, root2)
	if err != nil {
		t.Fatalf("first consecutive root rotation rejected by Go oracle: %v", err)
	}
	identity3, err := tuf.VerifyRotation(identity2, root2, root3)
	if err != nil {
		t.Fatalf("second consecutive root rotation rejected by Go oracle: %v", err)
	}
	goVerified, err := tuf.VerifyApplicable(identity3, bundle, host, name, aggregateNow)
	if err != nil {
		t.Fatalf("whole-graph applicability verification rejected by Go oracle: %v", err)
	}
	wantTarget := policy.TargetIdentity{Name: name,
		SHA256: policy.Digest([]byte("owned synthetic aggregate verification target")),
		Length: int64(len("owned synthetic aggregate verification target"))}
	if goVerified.Identity != wantTarget || goVerified.Applicability.AssignmentTarget != assignmentIdentity {
		t.Fatalf("Go applicable identities = target %+v assignment %+v; want target %+v assignment %+v",
			goVerified.Identity, goVerified.Applicability.AssignmentTarget, wantTarget, assignmentIdentity)
	}
	request := aggregateRequest{Enrolled: identity1, Rotations: []aggregateRotation{
		{RootBefore: root1, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root2}},
		{RootBefore: root2, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root3}},
	}, Final: aggregateFinal{Bundle: bundle, Host: host, Requested: name, Now: aggregateNow}}
	// Keep the raw-NUL cases beside the oracle comparison so both request JSON
	// and decoded metadata bytes are checked against Go's rejection behavior.
	nulMetadataRequest := request
	nulMetadataRequest.Final.Bundle.Timestamp = append(append([]byte{}, bundle.Timestamp...), 0, '{', '}')
	_, nulGoErr := tuf.VerifyRotation(identity1, root1, root2)
	if nulGoErr != nil {
		t.Fatalf("Go rejected valid rotation before metadata NUL case: %v", nulGoErr)
	}
	_, nulGoErr = tuf.VerifyApplicable(identity3, nulMetadataRequest.Final.Bundle, host, name, aggregateNow)
	assertGoMetadataFailure(t, nulGoErr, "timestamp")
	nulNative := runAggregateNative(t, exe, nulMetadataRequest)
	if nulNative.Accepted || nulNative.Stage != "metadata" || nulNative.Phase != "timestamp" ||
		nulNative.Error != "metadata" || nulNative.Activated {
		t.Fatalf("metadata NUL native result = %+v; want metadata/timestamp rejection", nulNative)
	}
	requestRaw, err := json.Marshal(request)
	if err != nil {
		t.Fatal(err)
	}
	malformedRequest := append(append([]byte{}, requestRaw...), 0, '{', '}')
	if err := json.Unmarshal(malformedRequest, new(any)); err == nil {
		t.Fatal("Go accepted a request containing a raw NUL suffix")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, "--aggregate-work")
	cmd.Dir = t.TempDir()
	cmd.Stdin = strings.NewReader(string(malformedRequest))
	if output, err := cmd.Output(); err == nil {
		t.Fatalf("native accepted raw NUL request suffix, output %s", output)
	}
	got := runAggregateNative(t, exe, request)
	const wantSignatureChecks = 22
	const wantSignedBytesChecked = 58504
	if !got.Accepted || got.Stage != "accepted" || got.Error != "" || got.Phase != "accepted" || got.Activated ||
		got.SignatureChecks != wantSignatureChecks || got.SignedBytesChecked != wantSignedBytesChecked ||
		got.Target != goVerified.Identity || got.Assignment != goVerified.Applicability.AssignmentTarget {
		t.Fatalf("aggregate result = %+v; want accepted, exact applicable identities, %d checks/%d signed bytes",
			got, wantSignatureChecks, wantSignedBytesChecked)
	}
	wantPhaseChecks := map[string]int{"rotation": 12, "root": 2, "timestamp": 2,
		"snapshot": 2, "targets": 2, "channel": 2}
	if len(got.ChecksByPhase) != len(wantPhaseChecks) {
		t.Fatalf("phase work = %#v; want %#v", got.ChecksByPhase, wantPhaseChecks)
	}
	for phase, count := range wantPhaseChecks {
		if got.ChecksByPhase[phase] != count {
			t.Fatalf("%s checks = %d, want %d", phase, got.ChecksByPhase[phase], count)
		}
	}
	t.Logf("PASS aggregate workload: seven-role graph, 2-of-3 thresholds, two consecutive rotations; 69 keypairs generated, 45 distinct keys embedded; %d signature checks/%d signed bytes; exe_sha256=%x; phases=%#v",
		got.SignatureChecks, got.SignedBytesChecked, exeDigest, got.ChecksByPhase)

	badRotationRoot := aggregateRoot(t, keys2, root2Keys,
		append(append([]aggregateKey{}, keys["root"][:1]...), root2Keys[:aggregateThreshold]...), 2)
	_, goRotationErr := tuf.VerifyRotation(identity1, root1, badRotationRoot)
	assertGoSignatureFailure(t, goRotationErr, "rotation")
	badRotation := request
	badRotation.Rotations = []aggregateRotation{{RootBefore: root1,
		Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: badRotationRoot}}}
	badRotationResult := runAggregateNative(t, exe, badRotation)
	if badRotationResult.Accepted || badRotationResult.Stage != "rotation" || badRotationResult.Phase != "rotation" ||
		badRotationResult.Error != "signature" || badRotationResult.Activated || badRotationResult.SignatureChecks != 3 {
		t.Fatalf("native old-root threshold result = %+v; want rotation/signature rejection after 3 checks", badRotationResult)
	}

	badBundle, _, _ := aggregateBundle(t, keys3, root3, keys3["dev"][:1])
	_, goChannelErr := tuf.VerifyApplicable(identity3, badBundle, host, name, aggregateNow)
	assertGoSignatureFailure(t, goChannelErr, "channel")
	badChannel := request
	badChannel.Final.Bundle = badBundle
	badChannelResult := runAggregateNative(t, exe, badChannel)
	if badChannelResult.Accepted || badChannelResult.Stage != "metadata" || badChannelResult.Phase != "channel" ||
		badChannelResult.Error != "signature" || badChannelResult.Activated || badChannelResult.SignatureChecks != 21 {
		t.Fatalf("native below-threshold dev result = %+v; want channel/signature rejection after 21 checks", badChannelResult)
	}
}

func TestAggregateLateThresholdWork(t *testing.T) {
	exe := os.Getenv("MOTCHI_NATIVE_TUF_AGGREGATE_EXE")
	if exe == "" {
		t.Skip("native aggregate work check NOT_RUN; executable not supplied")
	}
	if !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_TUF_AGGREGATE_EXE must be an absolute path")
	}
	if info, err := os.Stat(exe); err != nil || !info.Mode().IsRegular() {
		t.Fatalf("native aggregate executable is unavailable: %v", err)
	}

	keys1 := aggregateKeyringFor(t)
	root1 := aggregateRoot(t, keys1, keys1["root"], keys1["root"], 1, keys1["root"][0])
	keys2 := aggregateKeyringFor(t)
	root2Keys := keys2["root"]
	keys2["root"] = root2Keys
	root2Signers := append(append([]aggregateKey{}, keys1["root"]...), root2Keys...)
	root2 := aggregateRoot(t, keys2, root2Keys, root2Signers, 2,
		keys1["root"][0], root2Keys[0])
	keys3 := aggregateKeyringFor(t)
	root3Keys := keys3["root"]
	keys3["root"] = root3Keys
	root3Signers := append(append([]aggregateKey{}, root2Keys...), root3Keys...)
	root3 := aggregateRoot(t, keys3, root3Keys, root3Signers, 3,
		root2Keys[0], root3Keys[0])
	identity1 := aggregateIdentity(1, root1)
	identity2, err := tuf.VerifyRotation(identity1, root1, root2)
	if err != nil {
		t.Fatalf("first late-threshold rotation rejected by Go oracle: %v", err)
	}
	identity3, err := tuf.VerifyRotation(identity2, root2, root3)
	if err != nil {
		t.Fatalf("second late-threshold rotation rejected by Go oracle: %v", err)
	}
	bundle, name, assignmentIdentity := aggregateBundle(t, keys3, root3, nil, 1)
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev,
		Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
	goVerified, err := tuf.VerifyApplicable(identity3, bundle, host, name, aggregateNow)
	if err != nil || goVerified.Applicability.AssignmentTarget != assignmentIdentity {
		t.Fatalf("Go oracle rejected late-threshold graph or changed assignment identity: %v", err)
	}
	request := aggregateRequest{Enrolled: identity1, Rotations: []aggregateRotation{
		{RootBefore: root1, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root2}},
		{RootBefore: root2, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root3}},
	}, Final: aggregateFinal{Bundle: bundle, Host: host, Requested: name, Now: aggregateNow}}
	requestRaw, err := json.Marshal(request)
	if err != nil {
		t.Fatal(err)
	}
	first := runAggregateNative(t, exe, request)
	second := runAggregateNative(t, exe, request)
	if !first.Accepted || first.Stage != "accepted" || first.Error != "" || first.Phase != "accepted" || first.Activated ||
		first.Target != goVerified.Identity || first.Assignment != goVerified.Applicability.AssignmentTarget {
		t.Fatalf("late-threshold aggregate result = %+v; want Go-parity acceptance without activation", first)
	}
	wantAcceptedPhases := map[string]int{"rotation": 18, "root": 3, "timestamp": 3,
		"snapshot": 3, "targets": 3, "channel": 3}
	wantAcceptedMetadataBytes := 2*len(root2) + 2*len(root3) + len(root1) +
		len(bundle.Timestamp) + len(bundle.Snapshot) + len(bundle.Targets) + len(bundle.Channel)
	if first.SignatureChecks != 33 || first.SignatureChecks != sumPhaseChecks(wantAcceptedPhases) ||
		!reflect.DeepEqual(first.ChecksByPhase, wantAcceptedPhases) {
		t.Fatalf("late-threshold checks = %d by phase %#v; want 33 total and %#v",
			first.SignatureChecks, first.ChecksByPhase, wantAcceptedPhases)
	}
	if first.RequestBytesParsed != len(requestRaw) || first.MetadataBytesParsed != wantAcceptedMetadataBytes ||
		first.CanonicalBytesProduced <= 0 {
		t.Fatalf("late-threshold byte work = request %d/%d, metadata %d/%d, canonical %d",
			first.RequestBytesParsed, len(requestRaw), first.MetadataBytesParsed,
			wantAcceptedMetadataBytes, first.CanonicalBytesProduced)
	}
	wantAcceptedSignedBytes := 3*canonicalSignedBytes(t, root1) + 9*canonicalSignedBytes(t, root2) +
		9*canonicalSignedBytes(t, root3) + 3*(canonicalSignedBytes(t, bundle.Timestamp)+
		canonicalSignedBytes(t, bundle.Snapshot)+canonicalSignedBytes(t, bundle.Targets)+
		canonicalSignedBytes(t, bundle.Channel))
	if first.SignedBytesChecked != wantAcceptedSignedBytes {
		t.Fatalf("late-threshold signed bytes = %d; want %d from canonical role payloads",
			first.SignedBytesChecked, wantAcceptedSignedBytes)
	}
	if !reflect.DeepEqual(first, second) {
		t.Fatalf("same request produced nondeterministic aggregate work: first=%+v second=%+v", first, second)
	}
	t.Logf("PASS late-threshold workload: two consecutive 2-of-3 root rotations and seven-role final graph; request=%d metadata=%d canonical=%d bytes, signatures=%d/%d signed bytes; activated=false",
		first.RequestBytesParsed, first.MetadataBytesParsed, first.CanonicalBytesProduced,
		first.SignatureChecks, first.SignedBytesChecked)

	// The first root in rotation two verifies at the late threshold, then the
	// next root has only one valid signature and fails after reaching its last
	// available signature.
	failedRoot := aggregateRoot(t, keys3, root3Keys,
		append(append([]aggregateKey{}, root2Keys...), root3Keys[:2]...), 3,
		root2Keys[0], root3Keys[0])
	_, goFailure := tuf.VerifyRotation(identity2, root2, failedRoot)
	assertGoSignatureFailure(t, goFailure, "rotation")
	failedRequest := request
	failedRequest.Rotations = []aggregateRotation{
		request.Rotations[0],
		{RootBefore: root2, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: failedRoot}},
	}
	failedRequestRaw, err := json.Marshal(failedRequest)
	if err != nil {
		t.Fatal(err)
	}
	failed := runAggregateNative(t, exe, failedRequest)
	wantFailedSignedBytes := 3*canonicalSignedBytes(t, root1) + 9*canonicalSignedBytes(t, root2) +
		5*canonicalSignedBytes(t, failedRoot)
	if failed.Accepted || failed.Stage != "rotation" || failed.Phase != "rotation" ||
		failed.Error != "signature" || failed.Activated || failed.SignatureChecks != 17 ||
		!reflect.DeepEqual(failed.ChecksByPhase, map[string]int{"rotation": 17}) ||
		failed.SignedBytesChecked != wantFailedSignedBytes ||
		failed.RequestBytesParsed != len(failedRequestRaw) ||
		failed.MetadataBytesParsed != len(root1)+2*len(root2)+len(failedRoot) ||
		failed.CanonicalBytesProduced <= 0 {
		t.Fatalf("late-threshold failure result = %+v; want final rotation signature rejection with accumulated work", failed)
	}
	t.Logf("PASS late-threshold failure: request=%d bytes, two rotations accumulated %d checks/%d signed bytes and %d metadata/%d canonical bytes; activated=false",
		failed.RequestBytesParsed, failed.SignatureChecks, failed.SignedBytesChecked,
		failed.MetadataBytesParsed, failed.CanonicalBytesProduced)
}

func TestAggregateHighAuthorizedKeyWork(t *testing.T) {
	exe := os.Getenv("MOTCHI_NATIVE_TUF_AGGREGATE_EXE")
	if exe == "" {
		t.Skip("native aggregate work check NOT_RUN; executable not supplied")
	}
	if !filepath.IsAbs(exe) {
		t.Fatal("MOTCHI_NATIVE_TUF_AGGREGATE_EXE must be an absolute path")
	}
	const keyCount, invalidPrefix = 32, 30
	keys1 := aggregateKeyringForCount(t, keyCount)
	root1 := aggregateRoot(t, keys1, keys1["root"], keys1["root"], 1, keys1["root"][:invalidPrefix]...)
	keys2 := aggregateKeyringForCount(t, keyCount)
	root2Keys := keys2["root"]
	root2Signers := append(append([]aggregateKey{}, keys1["root"]...), root2Keys...)
	root2Invalid := append(append([]aggregateKey{}, keys1["root"][:invalidPrefix]...), root2Keys[:invalidPrefix]...)
	root2 := aggregateRoot(t, keys2, root2Keys, root2Signers, 2, root2Invalid...)
	keys3 := aggregateKeyringForCount(t, keyCount)
	root3Keys := keys3["root"]
	root3Signers := append(append([]aggregateKey{}, root2Keys...), root3Keys...)
	root3Invalid := append(append([]aggregateKey{}, root2Keys[:invalidPrefix]...), root3Keys[:invalidPrefix]...)
	root3 := aggregateRoot(t, keys3, root3Keys, root3Signers, 3, root3Invalid...)
	identity1 := aggregateIdentity(1, root1)
	identity2, err := tuf.VerifyRotation(identity1, root1, root2)
	if err != nil {
		t.Fatalf("Go rejected first 32-key rotation: %v", err)
	}
	identity3, err := tuf.VerifyRotation(identity2, root2, root3)
	if err != nil {
		t.Fatalf("Go rejected second 32-key rotation: %v", err)
	}
	bundle, name, assignment := aggregateBundle(t, keys3, root3, nil, 1, invalidPrefix)
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
	goVerified, err := tuf.VerifyApplicable(identity3, bundle, host, name, aggregateNow)
	if err != nil || goVerified.Applicability.AssignmentTarget != assignment {
		t.Fatalf("Go rejected high-key graph or changed assignment: %v", err)
	}
	request := aggregateRequest{Enrolled: identity1, Rotations: []aggregateRotation{
		{RootBefore: root1, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root2}},
		{RootBefore: root2, Bundle: struct {
			Root []byte `json:"Root"`
		}{Root: root3}},
	}, Final: aggregateFinal{Bundle: bundle, Host: host, Requested: name, Now: aggregateNow}}
	requestRaw, err := json.Marshal(request)
	if err != nil {
		t.Fatal(err)
	}
	started := time.Now()
	got := runAggregateNative(t, exe, request)
	wholeCall := time.Since(started)
	repeated := runAggregateNative(t, exe, request)
	if !got.Accepted || got.Activated || got.Target != goVerified.Identity || got.Assignment != assignment {
		t.Fatalf("native high-key result = %+v; want Go-parity acceptance without activation", got)
	}
	wantAcceptedPhases := map[string]int{"rotation": 192, "root": 32, "timestamp": 32,
		"snapshot": 32, "targets": 32, "channel": 32}
	wantAcceptedMetadataBytes := len(root1) + 2*len(root2) + 2*len(root3) + len(bundle.Timestamp) +
		len(bundle.Snapshot) + len(bundle.Targets) + len(bundle.Channel)
	wantAcceptedSignedBytes := 32*canonicalSignedBytes(t, root1) + 96*canonicalSignedBytes(t, root2) +
		96*canonicalSignedBytes(t, root3) + 32*(canonicalSignedBytes(t, bundle.Timestamp)+
		canonicalSignedBytes(t, bundle.Snapshot)+canonicalSignedBytes(t, bundle.Targets)+
		canonicalSignedBytes(t, bundle.Channel))
	if got.SignatureChecks != 352 || got.SignatureChecks != sumPhaseChecks(wantAcceptedPhases) ||
		!reflect.DeepEqual(got.ChecksByPhase, wantAcceptedPhases) || got.SignedBytesChecked != wantAcceptedSignedBytes {
		t.Fatalf("high-key acceptance checks = %d by phase %#v and %d signed bytes; want 352, %#v, and %d",
			got.SignatureChecks, got.ChecksByPhase, got.SignedBytesChecked, wantAcceptedPhases, wantAcceptedSignedBytes)
	}
	if got.RequestBytesParsed != len(requestRaw) || got.MetadataBytesParsed != wantAcceptedMetadataBytes ||
		got.CanonicalBytesProduced <= 0 {
		t.Fatalf("high-key acceptance byte work = request %d/%d, metadata %d/%d, canonical %d",
			got.RequestBytesParsed, len(requestRaw), got.MetadataBytesParsed,
			wantAcceptedMetadataBytes, got.CanonicalBytesProduced)
	}
	if !reflect.DeepEqual(got, repeated) {
		t.Fatalf("same high-key acceptance request produced nondeterministic result: first=%+v repeated=%+v", got, repeated)
	}
	metaHashes := make(map[string]string)
	for name, raw := range map[string][]byte{"root1": root1, "root2": root2, "root3": root3,
		"timestamp": bundle.Timestamp, "snapshot": bundle.Snapshot, "targets": bundle.Targets, "channel": bundle.Channel} {
		digest := sha256.Sum256(raw)
		metaHashes[name] = hex.EncodeToString(digest[:])
	}
	requestDigest := sha256.Sum256(requestRaw)
	t.Logf("PASS synthetic 32-key-per-role graph: request=%d sha256=%x raw-metadata=%d canonical=%d; signatures=%d signed-bytes=%d checks=%#v; whole-call=%s; metadata sha256=%v; peak-process-memory=NOT_RUN (no process peak sampler in harness); activated=false",
		got.RequestBytesParsed, requestDigest, got.MetadataBytesParsed, got.CanonicalBytesProduced, got.SignatureChecks, got.SignedBytesChecked, got.ChecksByPhase, wholeCall, metaHashes)

	badBundle, _, _ := aggregateBundle(t, keys3, root3, keys3["dev"][:31], 1, invalidPrefix)
	_, goFailure := tuf.VerifyApplicable(identity3, badBundle, host, name, aggregateNow)
	assertGoSignatureFailure(t, goFailure, "channel")
	failedRequest := request
	failedRequest.Final.Bundle = badBundle
	failedRaw, err := json.Marshal(failedRequest)
	if err != nil {
		t.Fatal(err)
	}
	started = time.Now()
	failed := runAggregateNative(t, exe, failedRequest)
	failedCall := time.Since(started)
	repeatedFailure := runAggregateNative(t, exe, failedRequest)
	wantFailedPhases := map[string]int{"rotation": 192, "root": 32, "timestamp": 32,
		"snapshot": 32, "targets": 32, "channel": 31}
	wantFailedMetadataBytes := len(root1) + 2*len(root2) + 2*len(root3) + len(badBundle.Timestamp) +
		len(badBundle.Snapshot) + len(badBundle.Targets) + len(badBundle.Channel)
	wantFailedSignedBytes := 32*canonicalSignedBytes(t, root1) + 96*canonicalSignedBytes(t, root2) +
		96*canonicalSignedBytes(t, root3) + 32*(canonicalSignedBytes(t, badBundle.Timestamp)+
		canonicalSignedBytes(t, badBundle.Snapshot)+canonicalSignedBytes(t, badBundle.Targets)) +
		31*canonicalSignedBytes(t, badBundle.Channel)
	if failed.Accepted || failed.Stage != "metadata" || failed.Phase != "channel" || failed.Error != "signature" ||
		failed.Activated || failed.SignatureChecks != 351 || failed.SignatureChecks != sumPhaseChecks(wantFailedPhases) ||
		!reflect.DeepEqual(failed.ChecksByPhase, wantFailedPhases) || failed.SignedBytesChecked != wantFailedSignedBytes {
		t.Fatalf("high-key rejection result = %+v; want channel signature rejection with 351 checks, phases %#v, and %d signed bytes",
			failed, wantFailedPhases, wantFailedSignedBytes)
	}
	if failed.RequestBytesParsed != len(failedRaw) || failed.MetadataBytesParsed != wantFailedMetadataBytes ||
		failed.CanonicalBytesProduced <= 0 {
		t.Fatalf("high-key rejection byte work = request %d/%d, metadata %d/%d, canonical %d",
			failed.RequestBytesParsed, len(failedRaw), failed.MetadataBytesParsed,
			wantFailedMetadataBytes, failed.CanonicalBytesProduced)
	}
	if !reflect.DeepEqual(failed, repeatedFailure) {
		t.Fatalf("same high-key rejection request produced nondeterministic result: first=%+v repeated=%+v", failed, repeatedFailure)
	}
	t.Logf("PASS high-key late insufficient threshold: request=%d raw-metadata=%d canonical=%d; signatures=%d signed-bytes=%d checks=%#v; whole-call=%s; peak-process-memory=NOT_RUN; activated=false",
		failed.RequestBytesParsed, failed.MetadataBytesParsed, failed.CanonicalBytesProduced, failed.SignatureChecks, failed.SignedBytesChecked, failed.ChecksByPhase, failedCall)
}

func sumPhaseChecks(phases map[string]int) int {
	total := 0
	for _, count := range phases {
		total += count
	}
	return total
}
