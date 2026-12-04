package tuf_test

// Test-only differential boundary for the Windows native verifier. The Go
// verifier and disposable state store are the oracle. No payload is executed.
import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"sort"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

type nativeParityInput struct {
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

type nativeParityVerified struct {
	Identity      policy.TargetIdentity `json:"identity"`
	Custom        policy.TargetCustom   `json:"custom"`
	Applicability policy.Applicability  `json:"applicability"`
	Roles         policy.RoleFloors     `json:"roles"`
	Expires       time.Time             `json:"expires"`
}

type nativeParityResult struct {
	Stage          string                `json:"stage"`
	Error          string                `json:"error"`
	TargetRequests int                   `json:"targetRequests"`
	State          policy.State          `json:"state"`
	Verified       *nativeParityVerified `json:"verified"`
}

type nativeParityVector struct {
	Name     string             `json:"name"`
	Input    nativeParityInput  `json:"input"`
	Expected nativeParityResult `json:"expected"`
}

func nativeParityError(err error) string {
	for _, entry := range []struct {
		err  error
		name string
	}{
		{tuf.ErrMetadata, "metadata"},
		{tuf.ErrSignature, "signature"},
		{tuf.ErrBinding, "binding"},
		{tuf.ErrTarget, "target"},
		{policy.ErrInvalid, "invalid"},
		{policy.ErrExpired, "expired"},
		{policy.ErrRollback, "rollback"},
		{policy.ErrClock, "clock"},
	} {
		if errors.Is(err, entry.err) {
			return entry.name
		}
	}
	return "unexpected"
}

// Re-encode the signed object with different member order and whitespace,
// retaining its signatures. The verifier must canonicalize signed JSON before
// checking them rather than verifying the original byte slice.
func reencodeSignedMetadata(t *testing.T, raw []byte) []byte {
	t.Helper()
	var envelope struct {
		Signed     json.RawMessage `json:"signed"`
		Signatures json.RawMessage `json:"signatures"`
	}
	must(t, json.Unmarshal(raw, &envelope))
	if len(envelope.Signed) == 0 || len(envelope.Signatures) == 0 {
		t.Fatal("metadata envelope is missing signed content or signatures")
	}
	var fields map[string]json.RawMessage
	must(t, json.Unmarshal(envelope.Signed, &fields))
	keys := make([]string, 0, len(fields))
	for key := range fields {
		keys = append(keys, key)
	}
	sort.Sort(sort.Reverse(sort.StringSlice(keys)))

	var signed bytes.Buffer
	signed.WriteString("{\n")
	for i, key := range keys {
		encodedKey, err := json.Marshal(key)
		must(t, err)
		signed.WriteString("  ")
		signed.Write(encodedKey)
		signed.WriteString(": ")
		signed.Write(fields[key])
		if i+1 < len(keys) {
			signed.WriteByte(',')
		}
		signed.WriteByte('\n')
	}
	signed.WriteByte('}')

	result := []byte("{\"signatures\":")
	result = append(result, envelope.Signatures...)
	result = append(result, []byte(",\"signed\":")...)
	result = append(result, signed.Bytes()...)
	return append(result, '}')
}

func replaceMetadataSpecVersion(t *testing.T, raw []byte, version string) []byte {
	t.Helper()
	var envelope map[string]json.RawMessage
	must(t, json.Unmarshal(raw, &envelope))
	var signed map[string]json.RawMessage
	must(t, json.Unmarshal(envelope["signed"], &signed))
	signed["spec_version"], _ = json.Marshal(version)
	envelope["signed"], _ = json.Marshal(signed)
	result, err := json.Marshal(envelope)
	must(t, err)
	return result
}

func appendSignature(t *testing.T, raw []byte, keyID, signature string, duplicateLast bool) []byte {
	t.Helper()
	var envelope struct {
		Signatures []json.RawMessage `json:"signatures"`
		Signed     json.RawMessage   `json:"signed"`
	}
	must(t, json.Unmarshal(raw, &envelope))
	if duplicateLast {
		if len(envelope.Signatures) == 0 {
			t.Fatal("metadata envelope has no signature to duplicate")
		}
		envelope.Signatures = append(envelope.Signatures, bytes.Clone(envelope.Signatures[len(envelope.Signatures)-1]))
	} else {
		encoded, err := json.Marshal(struct {
			KeyID string `json:"keyid"`
			Sig   string `json:"sig"`
		}{keyID, signature})
		must(t, err)
		envelope.Signatures = append(envelope.Signatures, encoded)
	}
	result, err := json.Marshal(envelope)
	must(t, err)
	return result
}

func resignTimestamp(t *testing.T, raw []byte, keys []testKey, edit func(*metadata.Metadata[metadata.TimestampType])) []byte {
	t.Helper()
	var doc metadata.Metadata[metadata.TimestampType]
	_, err := doc.FromBytes(raw)
	must(t, err)
	doc.ClearSignatures()
	edit(&doc)
	return encode(t, &doc, keys...)
}

func replaceTimestampField(t *testing.T, raw []byte, field string, value any) []byte {
	t.Helper()
	var envelope map[string]json.RawMessage
	var signed map[string]json.RawMessage
	must(t, json.Unmarshal(raw, &envelope))
	must(t, json.Unmarshal(envelope["signed"], &signed))
	encoded, err := json.Marshal(value)
	must(t, err)
	signed[field] = encoded
	envelope["signed"], err = json.Marshal(signed)
	must(t, err)
	result, err := json.Marshal(envelope)
	must(t, err)
	return result
}

// Keep the V2 order identical to the existing pipeline: metadata, read-only
// preflight, exact payload, atomic acceptance. A rejection must not change
// the disposable state's bytes. The counter models admission of the target
// request; it is not evidence of an actual HTTP transfer or launch.
func nativeParityOracle(t *testing.T, p *launchDouble, in nativeParityInput) nativeParityResult {
	t.Helper()
	ctx := context.Background()
	before, err := os.ReadFile(p.store.Path)
	must(t, err)
	result := nativeParityResult{State: in.State}
	finish := func(stage string, failure error) nativeParityResult {
		result.Stage = stage
		if failure != nil {
			result.Error = nativeParityError(failure)
			if !bytes.Equal(before, mustRead(t, p.store.Path)) {
				t.Fatal("rejected parity vector modified trust state")
			}
		}
		result.State, err = p.store.Snapshot(ctx)
		must(t, err)
		return result
	}
	state := in.State
	if len(in.RootBefore) != 0 {
		rotated, rotateErr := tuf.VerifyRotation(state.Root, in.RootBefore, in.Bundle.Root)
		if rotateErr != nil {
			return finish("rotation", rotateErr)
		}
		if rotateErr = p.store.RotateRoot(ctx, state.Environment, state.Root, rotated); rotateErr != nil {
			return finish("rotation", rotateErr)
		}
		state, err = p.store.Snapshot(ctx)
		must(t, err)
	}
	effective, err := p.store.ClockPolicy.Check(in.Now, state.LastTrustedNano)
	if err != nil {
		return finish("clock", err)
	}
	v, err := tuf.VerifyApplicable(state.Root, in.Bundle, in.Host, in.Requested, effective)
	if err != nil {
		return finish("metadata", err)
	}
	result.Verified = &nativeParityVerified{v.Identity, v.Custom, v.Applicability, v.Roles, v.Expires}
	if err = p.store.CheckApplicable(ctx, in.Host.Environment, v.Roles, v.Identity, v.Custom, v.Applicability, v.Expires); err != nil {
		return finish("preflight", err)
	}
	result.TargetRequests = 1
	if err = v.VerifyBytes(in.ObservedPath, in.Payload); err != nil {
		return finish("payload", err)
	}
	if err = p.store.AcceptApplicable(ctx, in.Host.Environment, v.Roles, v.Identity, v.Custom, v.Applicability, v.Expires); err != nil {
		return finish("commit", err)
	}
	return finish("accepted", nil)
}

// An explicitly supplied test-only executable receives input only, not the
// expected result. The ordinary Go suite never starts an external process.
// Never point this variable at the shipping provisioner or a downloaded runtime.
func compareNativeParity(t *testing.T, exe string, vector nativeParityVector) {
	t.Helper()
	raw, err := json.Marshal(vector.Input)
	must(t, err)
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, "--parity-stdin")
	cmd.Stdin = bytes.NewReader(raw)
	cmd.Dir = t.TempDir()
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("native verifier failed: %v", err)
	}
	if len(out) > 1024*1024 {
		t.Fatal("native parity response exceeds 1 MiB")
	}
	var actual nativeParityResult
	dec := json.NewDecoder(bytes.NewReader(out))
	dec.DisallowUnknownFields()
	must(t, dec.Decode(&actual))
	if err = dec.Decode(new(any)); err != io.EOF {
		t.Fatal("native parity response has trailing content")
	}
	if !reflect.DeepEqual(actual, vector.Expected) {
		want, _ := json.Marshal(vector.Expected)
		got, _ := json.Marshal(actual)
		t.Fatalf("native parity mismatch\nwant: %s\n got: %s", want, got)
	}
}

func TestNativeVerifierParityCorpus(t *testing.T) {
	keys := fixtureKeys(t)
	expiry := now.Add(30 * time.Minute)
	baseOpts := applicableOptions(expiry)
	base := makeRepository(t, keys, baseOpts)
	currentOpts := baseOpts
	currentOpts.version, currentOpts.ordinal = 2, 2
	current := makeRepository(t, keys, currentOpts)
	crossChannelPriorOpts := baseOpts
	crossChannelPriorOpts.version, crossChannelPriorOpts.channelVersion, crossChannelPriorOpts.ordinal = 2, 2, 2
	crossChannelPrior := makeRepository(t, keys, crossChannelPriorOpts)
	rotatedKeys := freshKeys(t, 3)
	rotationSigners := append(append([]testKey{}, keys["root"][:2]...), rotatedKeys[:2]...)
	rotated := base
	rotated.bundle.Root = fixtureRoot(t, keys, rotatedKeys, rotationSigners, 2)
	rotated.root = rootIdentity(2, rotated.bundle.Root)
	rotatedShort := rotated
	rotatedShort.bundle.Root = fixtureRoot(t, keys, rotatedKeys,
		append(append([]testKey{}, keys["root"][:2]...), rotatedKeys[:1]...), 2)
	rotatedPriorShort := rotated
	rotatedPriorShort.bundle.Root = fixtureRoot(t, keys, rotatedKeys,
		append(append([]testKey{}, keys["root"][:1]...), rotatedKeys[:2]...), 2)
	noncanonicalYEncoding := "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"
	if len(noncanonicalYEncoding) != 64 {
		t.Fatal("noncanonical Ed25519 public-key encoding must be 32 bytes")
	}
	noncanonicalAuthorizedKeyRoot := func() []byte {
		var root metadata.Metadata[metadata.RootType]
		_, err := root.FromBytes(base.bundle.Root)
		must(t, err)
		noncanonicalKey := &metadata.Key{Type: metadata.KeyTypeEd25519, Scheme: metadata.KeySchemeEd25519,
			Value: metadata.KeyVal{PublicKey: noncanonicalYEncoding}}
		noncanonicalKeyID, err := noncanonicalKey.ID()
		must(t, err)
		root.Signed.Keys[noncanonicalKeyID] = noncanonicalKey
		root.Signed.Roles["timestamp"].KeyIDs = []string{noncanonicalKeyID}
		return encode(t, &root, keys["root"][:2]...)
	}()
	noncanonicalKeyRepo := base
	noncanonicalKeyRepo.bundle.Root = noncanonicalAuthorizedKeyRoot
	noncanonicalKeyRepo.root = rootIdentity(1, noncanonicalAuthorizedKeyRoot)

	type parityCase struct {
		name, stage, failure string
		repo                 repository
		enrolled             policy.MetadataIdentity
		prior                *repository
		rootBefore           []byte
		crossChannelFloor    bool
		mutate               func(*nativeParityInput)
	}
	withOptions := func(edit func(*repositoryOptions)) repository {
		opts := baseOpts
		edit(&opts)
		return makeRepository(t, keys, opts)
	}
	cases := []parityCase{
		{name: "accepted", stage: "accepted", repo: base},
		{name: "timestamp-expiry-ten-zero-fraction", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			// Go parses this spelling to the same instant and canonical signed
			// bytes as the whole-second form, so retain the original signature.
			timestampExpiry := now.Add(time.Hour)
			wholeSecond := []byte(`"` + timestampExpiry.UTC().Format(time.RFC3339) + `"`)
			fractional := []byte(`"` + timestampExpiry.UTC().Format("2006-01-02T15:04:05") + `.0000000000Z` + `"`)
			if !bytes.Contains(i.Bundle.Timestamp, wholeSecond) {
				t.Fatal("timestamp fixture does not contain its whole-second expiry")
			}
			i.Bundle.Timestamp = bytes.Replace(i.Bundle.Timestamp, wholeSecond, fractional, 1)
		}},
		{name: "reencoded-canonical-json-signature", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = reencodeSignedMetadata(t, i.Bundle.Timestamp)
		}},
		{name: "sequential-root-rotation", stage: "accepted", repo: rotated, rootBefore: base.bundle.Root},
		{name: "root-rotation-successor-threshold-shortfall", stage: "rotation", failure: "signature", repo: rotatedShort, rootBefore: base.bundle.Root},
		{name: "root-rotation-prior-threshold-shortfall", stage: "rotation", failure: "signature", repo: rotatedPriorShort, rootBefore: base.bundle.Root},
		{name: "root-authorized-noncanonical-y-timestamp-key", stage: "metadata", failure: "metadata", repo: noncanonicalKeyRepo, enrolled: noncanonicalKeyRepo.root},
		{name: "wrong-root-bytes", stage: "metadata", failure: "binding", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Root = append(bytes.Clone(i.Bundle.Root), ' ')
		}},
		{name: "wrong-timestamp-key", stage: "metadata", failure: "signature", repo: withOptions(func(o *repositoryOptions) {
			o.timestampSigner = freshKeys(t, 1)
		})},
		{name: "targets-threshold-shortfall", stage: "metadata", failure: "signature", repo: withOptions(func(o *repositoryOptions) {
			o.targetsSigner = keys["targets"][:1]
		})},
		{name: "wrong-channel-signature", stage: "metadata", failure: "signature", repo: withOptions(func(o *repositoryOptions) {
			o.channelSigner = keys["beta"]
		})},
		{name: "mixed-snapshot", stage: "metadata", failure: "binding", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Snapshot = current.bundle.Snapshot
		}},
		{name: "malformed-json", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = []byte("{\"signed\":")
		}},
		{name: "duplicate-member", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = append([]byte("{\"signatures\":[],"), i.Bundle.Timestamp[1:]...)
		}},
		{name: "unsupported-spec-version-major", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceMetadataSpecVersion(t, i.Bundle.Timestamp, "2.0")
		}},
		{name: "invalid-spec-version-components", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceMetadataSpecVersion(t, i.Bundle.Timestamp, "1.0.0.0")
		}},
		{name: "duplicate-signature-keyid", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = appendSignature(t, i.Bundle.Timestamp, "", "", true)
		}},
		{name: "malformed-unauthorized-signature", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = appendSignature(t, i.Bundle.Timestamp, "not-in-root", "zz", false)
		}},
		{name: "duplicate-unauthorized-keyid", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = appendSignature(t, i.Bundle.Timestamp, "not-in-root", "00", false)
			i.Bundle.Timestamp = appendSignature(t, i.Bundle.Timestamp, "not-in-root", "00", false)
		}},
		{name: "malformed-unauthorized-signature-type", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			var envelope map[string]json.RawMessage
			must(t, json.Unmarshal(i.Bundle.Timestamp, &envelope))
			var signatures []json.RawMessage
			must(t, json.Unmarshal(envelope["signatures"], &signatures))
			signatures = append(signatures, json.RawMessage(`{"keyid":"not-in-root","sig":false}`))
			envelope["signatures"], _ = json.Marshal(signatures)
			i.Bundle.Timestamp, _ = json.Marshal(envelope)
		}},
		{name: "unsupported-spec-version-99", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.SpecVersion = "99.0.0"
			})
		}},
		{name: "timestamp-expiry-before-representable-utc", stage: "metadata", failure: "expired", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.Expires = time.Date(0, time.January, 1, 0, 0, 0, 0, time.UTC)
			})
		}},
		{name: "timestamp-expiry-invalid-month", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceTimestampField(t, i.Bundle.Timestamp, "expires", "2026-13-01T00:00:00Z")
		}},
		{name: "timestamp-expiry-negative-hour-component", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceTimestampField(t, i.Bundle.Timestamp, "expires", "2026-01-01T-1:00:00Z")
		}},
		{name: "timestamp-expiry-wrong-type", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceTimestampField(t, i.Bundle.Timestamp, "expires", 1785672000)
		}},
		{name: "timestamp-expiry-non-utc-offset", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.Expires = now.Add(time.Hour).In(time.FixedZone("test", 3600))
			})
		}},
		{name: "timestamp-expiry-fractional-second", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.Expires = now.Add(time.Minute).Add(100 * time.Nanosecond)
			})
		}},
		{name: "timestamp-expiry-fraction-over-nanosecond-precision", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceTimestampField(t, i.Bundle.Timestamp, "expires", "2026-11-29T13:00:00.000000000123456789Z")
		}},
		{name: "timestamp-version-int64-max", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.version, o.channelVersion, o.ordinal = math.MaxInt64, math.MaxInt64, math.MaxInt64
		})},
		{name: "timestamp-version-uint64-overflow", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = replaceTimestampField(t, i.Bundle.Timestamp, "version", uint64(math.MaxUint64))
		}},
		{name: "maximum-safe-role-version-and-ordinal", stage: "accepted", repo: withOptions(func(o *repositoryOptions) {
			o.version, o.channelVersion, o.ordinal = 9_007_199_254_740_991, 9_007_199_254_740_991, 9_007_199_254_740_991
		})},
		{name: "role-version-above-maximum-safe-integer", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.version, o.channelVersion, o.ordinal = 9_007_199_254_740_992, 9_007_199_254_740_992, 9_007_199_254_740_992
		})},
		{name: "timestamp-extension-utf8-escaped", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.UnrecognizedFields = map[string]any{"é漢": map[string]any{"quote": "a\"b", "slash": "a/b", "line": "a\nb"}}
			})
		}},
		{name: "timestamp-extension-int64-safe-integer", stage: "metadata", failure: "signature", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.UnrecognizedFields = map[string]any{"extension_number": int64(9007199254740993)}
			})
		}},
		{name: "timestamp-extension-uint64-boundary", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			var envelope map[string]json.RawMessage
			must(t, json.Unmarshal(i.Bundle.Timestamp, &envelope))
			var signed map[string]json.RawMessage
			must(t, json.Unmarshal(envelope["signed"], &signed))
			signed["extension_number"] = json.RawMessage("18446744073709551615")
			envelope["signed"], _ = json.Marshal(signed)
			i.Bundle.Timestamp, _ = json.Marshal(envelope)
		}},
		{name: "timestamp-expiry-go-year-9999", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.Expires = time.Date(9999, time.December, 31, 23, 59, 59, 999999999, time.UTC)
			})
		}},
		{name: "signature-envelope-bounded-unauthorized-work", stage: "accepted", repo: base, mutate: func(i *nativeParityInput) {
			var envelope map[string]json.RawMessage
			must(t, json.Unmarshal(i.Bundle.Timestamp, &envelope))
			var signatures []json.RawMessage
			must(t, json.Unmarshal(envelope["signatures"], &signatures))
			for n := 0; n < 64; n++ {
				entry, err := json.Marshal(map[string]string{"keyid": fmt.Sprintf("untrusted-%03d", n), "sig": "00"})
				must(t, err)
				signatures = append(signatures, entry)
			}
			envelope["signatures"], _ = json.Marshal(signatures)
			i.Bundle.Timestamp, _ = json.Marshal(envelope)
		}},
		{name: "timestamp-extension-over-native-limit", stage: "metadata", failure: "metadata", repo: base, mutate: func(i *nativeParityInput) {
			i.Bundle.Timestamp = resignTimestamp(t, i.Bundle.Timestamp, keys["timestamp"], func(doc *metadata.Metadata[metadata.TimestampType]) {
				doc.Signed.UnrecognizedFields = map[string]any{"padding": strings.Repeat("p", 20_000)}
			})
		}},
		{name: "snapshot-link-sha512-valid", stage: "accepted", repo: withOptions(func(o *repositoryOptions) { o.metadataSHA512 = true })},
		{name: "snapshot-link-sha512-mismatch", stage: "metadata", failure: "binding", repo: withOptions(func(o *repositoryOptions) { o.metadataBadSHA512 = true })},
		{name: "snapshot-link-unsupported-hash", stage: "metadata", failure: "binding", repo: withOptions(func(o *repositoryOptions) { o.metadataUnsupportedHash = "sha3-256" })},
		{name: "target-sha512-valid", stage: "accepted", repo: withOptions(func(o *repositoryOptions) { o.targetSHA512 = true })},
		{name: "target-sha512-mismatch", stage: "payload", failure: "target", repo: withOptions(func(o *repositoryOptions) { o.targetSHA512 = true }), mutate: func(i *nativeParityInput) {
			i.Payload[len(i.Payload)-1] ^= 1
		}},
		{name: "target-sha256-correct-sha512-metadata-wrong", stage: "payload", failure: "target", repo: withOptions(func(o *repositoryOptions) { o.targetBadSHA512 = true })},
		{name: "target-unsupported-hash", stage: "payload", failure: "target", repo: withOptions(func(o *repositoryOptions) { o.targetUnsupportedHash = "sha3-256" })},
		{name: "assignment-exact-target-identity-mismatch", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.mutateAssignmentCustom = func(d *policy.AssignmentTargetCustom) { d.Target.SHA256 = strings.Repeat("0", 64) }
		})},
		{name: "expired-timestamp", stage: "metadata", failure: "expired", repo: withOptions(func(o *repositoryOptions) {
			o.expires = now.Add(-time.Second)
		})},
		{name: "timestamp-expiry-equality", stage: "metadata", failure: "expired", repo: withOptions(func(o *repositoryOptions) {
			o.expires = now
		})},
		{name: "missing-applicability", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.includeApplicability = false
		})},
		{name: "expired-applicability", stage: "metadata", failure: "expired", repo: withOptions(func(o *repositoryOptions) {
			o.applicabilityExpires = now
		})},
		{name: "wrong-applicability-role-version", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.mutateAssignmentCustom = func(d *policy.AssignmentTargetCustom) { d.SignedRole.Version++ }
		})},
		{name: "wrong-environment", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.environment = policy.Staging
		})},
		{name: "unknown-profile", stage: "metadata", failure: "invalid", repo: withOptions(func(o *repositoryOptions) {
			o.profile = "unknown"
		})},
		{name: "requested-path-traversal", stage: "metadata", failure: "target", repo: base, mutate: func(i *nativeParityInput) {
			i.Requested = "dev/../" + i.Requested
		}},
		{name: "observed-path-substitution", stage: "payload", failure: "target", repo: base, mutate: func(i *nativeParityInput) {
			i.ObservedPath = "beta/" + i.Requested
		}},
		{name: "corrupted-payload", stage: "payload", failure: "target", repo: base, mutate: func(i *nativeParityInput) {
			i.Payload[len(i.Payload)-1] ^= 1
		}},
		{name: "truncated-payload", stage: "payload", failure: "target", repo: base, mutate: func(i *nativeParityInput) {
			i.Payload = i.Payload[:len(i.Payload)-1]
		}},
		{name: "replayed-graph", stage: "preflight", failure: "rollback", repo: base, prior: &current},
		{name: "lower-ordinal-at-newer-version", stage: "preflight", failure: "rollback", prior: &current, repo: withOptions(func(o *repositoryOptions) {
			o.version = 3
		})},
		{name: "changed-channel-at-same-ordinal", stage: "preflight", failure: "rollback", prior: &base, repo: withOptions(func(o *repositoryOptions) {
			o.version = 2
		})},
		{name: "cross-channel-accepted-role-rollback-floor", stage: "preflight", failure: "rollback", repo: base, prior: &crossChannelPrior, crossChannelFloor: true},
		{name: "same-ordinal-freshness-renewal", stage: "accepted", prior: &base, repo: withOptions(func(o *repositoryOptions) {
			o.version, o.channelVersion = 2, 1
		})},
		{name: "forward-promotion", stage: "accepted", repo: current, prior: &base},
		{name: "repeat-exact-artifact", stage: "accepted", repo: base, prior: &base},
	}

	exe := os.Getenv("MOTCHI_NATIVE_VERIFIER_TEST_EXE")
	if exe != "" {
		if !filepath.IsAbs(exe) {
			t.Fatal("MOTCHI_NATIVE_VERIFIER_TEST_EXE must be an absolute path")
		}
		info, err := os.Stat(exe)
		must(t, err)
		if !info.Mode().IsRegular() {
			t.Fatal("native parity test executable must be a regular file")
		}
	} else {
		t.Log("Go oracle only; native differential execution NOT_RUN")
	}
	vectors := make([]nativeParityVector, 0, len(cases))
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			enrolled := tc.enrolled
			if enrolled.Version == 0 {
				enrolled = base.root
			}
			p := newPipeline(t, enrolled)
			if tc.prior != nil {
				must(t, p.tryApplicable(*tc.prior))
			}
			state, err := p.store.Snapshot(context.Background())
			must(t, err)
			in := nativeParityInput{
				Bundle: tc.repo.bundle, State: state, Host: host(), Now: now, Clock: p.store.ClockPolicy,
				RootBefore: bytes.Clone(tc.rootBefore), Requested: tc.repo.name,
				ObservedPath: "dev/" + tc.repo.name, Payload: bytes.Clone(tc.repo.target),
			}
			if tc.crossChannelFloor {
				accepted := in.State.Accepted[policy.Dev]
				accepted.Channel = policy.Beta
				in.State.Accepted = map[policy.Channel]policy.Accepted{policy.Beta: accepted}
				in.State.Applicable = map[policy.Channel]policy.ApplicableAccepted{}
				stateBytes, marshalErr := json.Marshal(in.State)
				must(t, marshalErr)
				must(t, os.WriteFile(p.store.Path, stateBytes, 0600))
			}
			if tc.mutate != nil {
				tc.mutate(&in)
			}
			got := nativeParityOracle(t, p, in)
			if got.Stage != tc.stage || got.Error != tc.failure {
				t.Fatalf("oracle stage/error = %s/%s; want %s/%s", got.Stage, got.Error, tc.stage, tc.failure)
			}
			if tc.failure != "" && !reflect.DeepEqual(got.State, in.State) {
				t.Fatal("rejected oracle vector activated a target or changed trust state")
			}
			if (tc.stage == "rotation" || tc.stage == "metadata") && got.TargetRequests != 0 {
				t.Fatal("pre-activation rejection requested target bytes")
			}
			if (tc.stage == "rotation" || tc.stage == "metadata") && got.Verified != nil {
				t.Fatalf("%s rejection produced a verified target", tc.stage)
			}
			wantRequests := 0
			if tc.stage == "accepted" || tc.stage == "payload" {
				wantRequests = 1
			}
			if got.TargetRequests != wantRequests {
				t.Fatalf("oracle target requests = %d, want %d", got.TargetRequests, wantRequests)
			}
			vector := nativeParityVector{tc.name, in, got}
			vectors = append(vectors, vector)
			if exe != "" {
				compareNativeParity(t, exe, vector)
			}
		})
	}
	if t.Failed() || len(vectors) != len(cases) {
		t.Fatal("incomplete oracle corpus")
	}
	if path := os.Getenv("MOTCHI_NATIVE_VERIFIER_CORPUS"); path != "" {
		raw, err := json.MarshalIndent(vectors, "", "  ")
		must(t, err)
		f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
		must(t, err)
		_, err = f.Write(append(raw, '\n'))
		closeErr := f.Close()
		must(t, err)
		must(t, closeErr)
	}
}
