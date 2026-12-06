package native_tuf_test

import (
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

type referenceCase struct {
	Name, Mode, Failure                     string
	Keys, Rotations, ChannelKeys            int
	ChannelInvalid, TimestampInvalid        int
	ChannelPadding, TimestampPadding        int
	RootKeyPadding, RootTimestampKeyPadding int
	Combined                                bool
}

func referenceKeyring(t *testing.T, version int, c referenceCase) aggregateKeyring {
	t.Helper()
	keys := aggregateKeyring{}
	for _, role := range []string{"root", "timestamp", "snapshot", "targets", "stable", "beta", "dev"} {
		count := c.Keys
		if role == "dev" {
			count = c.ChannelKeys
		}
		for i := 0; i < count; i++ {
			seed := sha256.Sum256([]byte(fmt.Sprintf("MOT-004 disposable reference fixture v1/%d/%s/%d", version, role, i)))
			private := ed25519.NewKeyFromSeed(seed[:])
			key, err := metadata.KeyFromPublicKey(private.Public())
			referenceRequire(t, err)
			if c.Combined && version == 1 && i == 0 && (role == "root" || role == "timestamp") {
				padding := c.RootKeyPadding
				if role == "timestamp" {
					padding = c.RootTimestampKeyPadding
				}
				key.UnrecognizedFields = map[string]any{"reference_padding": strings.Repeat("x", padding)}
			}
			id, err := key.ID()
			referenceRequire(t, err)
			signer, err := signature.LoadSigner(private, crypto.Hash(0))
			referenceRequire(t, err)
			keys[role] = append(keys[role], aggregateKey{key: key, id: id, signer: signer, private: private})
		}
	}
	return keys
}

func referenceRequire(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func referencePadBundle(t *testing.T, keys aggregateKeyring, bundle *tuf.Bundle, c referenceCase) {
	t.Helper()
	var channel metadata.Metadata[metadata.TargetsType]
	_, err := channel.FromBytes(bundle.Channel)
	referenceRequire(t, err)
	channel.Signed.UnrecognizedFields = map[string]any{"reference_padding": strings.Repeat("x", c.ChannelPadding)}
	channel.Signatures = nil
	bundle.Channel = encodeAggregate(t, &channel, keys["dev"]...)
	bundle.Channel = invalidateAggregateSignatures(t, bundle.Channel, keys["dev"][:c.ChannelInvalid]...)

	var snapshot metadata.Metadata[metadata.SnapshotType]
	_, err = snapshot.FromBytes(bundle.Snapshot)
	referenceRequire(t, err)
	snapshot.Signed.Meta["dev.json"] = aggregateLink(bundle.Channel, 1)
	snapshot.Signatures = nil
	bundle.Snapshot = encodeAggregate(t, &snapshot, keys["snapshot"]...)
	bundle.Snapshot = invalidateAggregateSignatures(t, bundle.Snapshot, keys["snapshot"][:c.Keys-2]...)

	var timestamp metadata.Metadata[metadata.TimestampType]
	_, err = timestamp.FromBytes(bundle.Timestamp)
	referenceRequire(t, err)
	timestamp.Signed.UnrecognizedFields = map[string]any{"reference_padding": strings.Repeat("x", c.TimestampPadding)}
	timestamp.Signed.Meta["snapshot.json"] = aggregateLink(bundle.Snapshot, 1)
	timestamp.Signatures = nil
	bundle.Timestamp = encodeAggregate(t, &timestamp, keys["timestamp"]...)
	bundle.Timestamp = invalidateAggregateSignatures(t, bundle.Timestamp, keys["timestamp"][:c.TimestampInvalid]...)
}

type referenceBoundedInput struct {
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

type referenceClock struct{}

func (referenceClock) Now() time.Time { return aggregateNow }

func referenceStore(t *testing.T) (policy.Store, policy.ClockPolicy) {
	t.Helper()
	clock := policy.ClockPolicy{Earliest: aggregateNow.Add(-time.Hour),
		Latest: aggregateNow.Add(48 * time.Hour), MaxRegression: 5 * time.Minute}
	store := policy.Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: referenceClock{},
		ClockPolicy: clock, Timeout: 5 * time.Second}
	return store, clock
}

func referenceRoot(t *testing.T, keys aggregateKeyring, authorized, signers []aggregateKey,
	version int64, invalid ...aggregateKey) []byte {
	t.Helper()
	extended := map[string]string{}
	standardIDs := func(original []aggregateKey) []aggregateKey {
		result := append([]aggregateKey(nil), original...)
		for index, key := range result {
			if len(key.key.UnrecognizedFields) == 0 {
				continue
			}
			plain, err := metadata.KeyFromPublicKey(key.private.Public())
			referenceRequire(t, err)
			id, err := plain.ID()
			referenceRequire(t, err)
			extended[id] = key.id
			result[index].id = id
		}
		return result
	}
	raw := aggregateRoot(t, keys, authorized, standardIDs(signers), version, standardIDs(invalid)...)
	if len(extended) == 0 {
		return raw
	}
	// The signer derives the key ID from the plain public key. The envelope
	// uses the authorized ID, which also hashes the synthetic key extension.
	var root metadata.Metadata[metadata.RootType]
	_, err := root.FromBytes(raw)
	referenceRequire(t, err)
	for index := range root.Signatures {
		original := root.Signatures[index].KeyID
		if id, ok := extended[original]; ok {
			root.Signatures[index].KeyID = id
		}
	}
	raw, err = root.ToBytes(false)
	referenceRequire(t, err)
	return raw
}
func referenceRequest(t *testing.T, c referenceCase) any {
	t.Helper()
	keys := referenceKeyring(t, 1, c)
	root := referenceRoot(t, keys, keys["root"], keys["root"], 1, keys["root"][:c.Keys-2]...)
	if c.Failure == "noncanonical" {
		var bad metadata.Metadata[metadata.RootType]
		_, err := bad.FromBytes(root)
		referenceRequire(t, err)
		key := &metadata.Key{Type: metadata.KeyTypeEd25519, Scheme: metadata.KeySchemeEd25519,
			Value: metadata.KeyVal{PublicKey: "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"}}
		id, err := key.ID()
		referenceRequire(t, err)
		bad.Signed.Keys[id] = key
		delete(bad.Signed.Keys, bad.Signed.Roles["timestamp"].KeyIDs[0])
		bad.Signed.Roles["timestamp"].KeyIDs[0] = id
		bad.Signatures = nil
		root = encodeAggregate(t, &bad, keys["root"]...)
	}
	enrolled := aggregateIdentity(1, root)
	rotations := make([]aggregateRotation, 0, c.Rotations)
	for i := 0; i < c.Rotations; i++ {
		successor := referenceKeyring(t, i+2, c)
		oldKeys, newKeys := keys["root"], successor["root"]
		oldInvalid, newInvalid := c.Keys-2, c.Keys-2
		if i == c.Rotations-1 {
			switch c.Failure {
			case "old-root":
				oldInvalid++
			case "new-root":
				newInvalid++
			}
		}
		signers := append(append([]aggregateKey{}, oldKeys...), newKeys...)
		invalid := append(append([]aggregateKey{}, oldKeys[:oldInvalid]...), newKeys[:newInvalid]...)
		next := referenceRoot(t, successor, newKeys, signers, int64(i+2), invalid...)
		rotation := aggregateRotation{RootBefore: root}
		rotation.Bundle.Root = next
		rotations = append(rotations, rotation)
		keys, root = successor, next
	}
	bundle, target, _ := aggregateBundle(t, keys, root, nil, 1, c.Keys-2)
	referencePadBundle(t, keys, &bundle, c)
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64",
		OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
	if c.Mode == "aggregate" {
		return aggregateRequest{Enrolled: enrolled, Rotations: rotations,
			Final: aggregateFinal{Bundle: bundle, Host: host, Requested: target, Now: aggregateNow}}
	}
	store, clock := referenceStore(t)
	ctx := context.Background()
	referenceRequire(t, store.Enroll(ctx, policy.Test, enrolled))
	state, err := store.Snapshot(ctx)
	referenceRequire(t, err)
	input := referenceBoundedInput{Bundle: bundle, State: state, Host: host, Now: aggregateNow, Clock: clock,
		Requested: target, ObservedPath: "dev/" + target, Payload: []byte("owned synthetic aggregate verification target")}
	if len(rotations) == 1 {
		input.RootBefore = rotations[0].RootBefore
	}
	return input
}

func TestMOT004ReferenceGenerate(t *testing.T) {
	dir := os.Getenv("MOTCHI_MOT004_REFERENCE_GENERATE")
	if dir == "" {
		t.Skip("explicit reference corpus directory required")
	}
	raw, err := os.ReadFile(filepath.Join(dir, "cases.json"))
	referenceRequire(t, err)
	var cases []referenceCase
	referenceRequire(t, json.Unmarshal(raw, &cases))
	seen := map[string]bool{}
	for _, c := range cases {
		if c.Name == "" || filepath.Base(c.Name) != c.Name || seen[c.Name] || c.Keys < 2 || c.Keys > 33 ||
			c.ChannelKeys < 2 || c.ChannelKeys > 33 || c.ChannelInvalid < 0 || c.ChannelInvalid >= c.ChannelKeys ||
			c.TimestampInvalid < 0 || c.TimestampInvalid >= c.Keys || c.Rotations < 0 || c.Rotations > 3 ||
			c.RootKeyPadding < 0 || c.RootKeyPadding > 260000 || c.RootTimestampKeyPadding < 0 || c.RootTimestampKeyPadding > 256 ||
			c.ChannelPadding < 0 || c.ChannelPadding > 2<<20 || c.TimestampPadding < 0 || c.TimestampPadding > 256 ||
			(c.Mode != "aggregate" && c.Mode != "bounded") || (c.Mode == "bounded" && c.Rotations > 1) ||
			(c.Mode == "aggregate" && c.Rotations == 0) {
			t.Fatalf("invalid reference fixture specification: %+v", c)
		}
		seen[c.Name] = true
		encoded, err := json.Marshal(referenceRequest(t, c))
		referenceRequire(t, err)
		file, err := os.OpenFile(filepath.Join(dir, c.Name+".json"), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		referenceRequire(t, err)
		_, err = file.Write(encoded)
		referenceRequire(t, err)
		referenceRequire(t, file.Close())
	}
}

func referenceError(err error) string {
	switch {
	case err == nil:
		return ""
	case errors.Is(err, tuf.ErrSignature):
		return "signature"
	case errors.Is(err, tuf.ErrBinding):
		return "binding"
	case errors.Is(err, tuf.ErrTarget):
		return "target"
	case errors.Is(err, policy.ErrClock):
		return "clock"
	case errors.Is(err, policy.ErrRollback):
		return "rollback"
	case errors.Is(err, policy.ErrInvalid):
		return "invalid"
	default:
		return "metadata"
	}
}

func referenceAggregateOracle(t *testing.T, raw []byte) map[string]any {
	t.Helper()
	var input aggregateRequest
	referenceRequire(t, json.Unmarshal(raw, &input))
	enrolled := input.Enrolled
	result := map[string]any{"accepted": false, "stage": "rotation", "error": "", "activated": false,
		"oracleError": ""}
	fail := func(err error) map[string]any {
		result["error"], result["oracleError"] = referenceError(err), err.Error()
		return result
	}
	for _, rotation := range input.Rotations {
		next, err := tuf.VerifyRotation(enrolled, rotation.RootBefore, rotation.Bundle.Root)
		if err != nil {
			return fail(err)
		}
		enrolled = next
	}
	result["stage"] = "metadata"
	final := input.Final
	verified, err := tuf.VerifyApplicable(enrolled, final.Bundle, final.Host, final.Requested, final.Now)
	if err != nil {
		return fail(err)
	}
	result["accepted"], result["stage"] = true, "accepted"
	result["target"], result["assignment"] = verified.Identity, verified.Applicability.AssignmentTarget
	return result
}

func referenceBoundedOracle(t *testing.T, raw []byte) map[string]any {
	t.Helper()
	var input referenceBoundedInput
	referenceRequire(t, json.Unmarshal(raw, &input))
	ctx := context.Background()
	store, _ := referenceStore(t)
	referenceRequire(t, store.Enroll(ctx, input.State.Environment, input.State.Root))
	state, err := store.Snapshot(ctx)
	referenceRequire(t, err)
	actualStart, err := json.Marshal(state)
	referenceRequire(t, err)
	expectedStart, err := json.Marshal(input.State)
	referenceRequire(t, err)
	if string(actualStart) != string(expectedStart) {
		t.Fatal("Go fixture state differs from the native request")
	}
	result := map[string]any{"targetRequests": 0, "verified": nil, "oracleError": ""}
	finish := func(stage string, failure error) map[string]any {
		state, err := store.Snapshot(ctx)
		referenceRequire(t, err)
		result["stage"], result["error"], result["state"] = stage, referenceError(failure), state
		if failure != nil {
			result["oracleError"] = failure.Error()
		}
		return result
	}
	if len(input.RootBefore) != 0 {
		next, err := tuf.VerifyRotation(state.Root, input.RootBefore, input.Bundle.Root)
		if err != nil {
			return finish("rotation", err)
		}
		if err := store.RotateRoot(ctx, state.Environment, state.Root, next); err != nil {
			return finish("rotation", err)
		}
		state, err = store.Snapshot(ctx)
		referenceRequire(t, err)
	}
	effective, err := input.Clock.Check(input.Now, state.LastTrustedNano)
	if err != nil {
		return finish("clock", err)
	}
	v, err := tuf.VerifyApplicable(state.Root, input.Bundle, input.Host, input.Requested, effective)
	if err != nil {
		return finish("metadata", err)
	}
	result["verified"] = map[string]any{"identity": v.Identity, "custom": v.Custom,
		"applicability": v.Applicability, "roles": v.Roles, "expires": v.Expires}
	if err = store.CheckApplicable(ctx, input.Host.Environment, v.Roles, v.Identity, v.Custom, v.Applicability, v.Expires); err != nil {
		return finish("preflight", err)
	}
	result["targetRequests"] = 1
	if err := v.VerifyBytes(input.ObservedPath, input.Payload); err != nil {
		return finish("payload", err)
	}
	if err = store.AcceptApplicable(ctx, input.Host.Environment, v.Roles, v.Identity, v.Custom, v.Applicability, v.Expires); err != nil {
		return finish("commit", err)
	}
	return finish("accepted", nil)
}

func TestMOT004ReferenceOracle(t *testing.T) {
	mode := os.Getenv("MOTCHI_MOT004_REFERENCE_ORACLE")
	if mode == "" {
		t.Skip("explicit reference oracle mode required")
	}
	const limit = 16 << 20
	raw, err := io.ReadAll(io.LimitReader(os.Stdin, limit+1))
	referenceRequire(t, err)
	if len(raw) == 0 || len(raw) > limit {
		t.Fatal("invalid request size")
	}
	var result map[string]any
	switch mode {
	case "aggregate":
		result = referenceAggregateOracle(t, raw)
	case "bounded":
		result = referenceBoundedOracle(t, raw)
	default:
		t.Fatal("unknown reference oracle mode")
	}
	encoded, err := json.Marshal(result)
	referenceRequire(t, err)
	fmt.Printf("MOT004_REFERENCE %s\n", encoded)
}
