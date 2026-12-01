package artifact

import (
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

var assignmentCustomFixtures = filepath.Join(fixtures, "assignment-target-custom")

func descriptorContext(t *testing.T, tufExpiry time.Time) AssignmentTargetContext {
	t.Helper()
	assignment, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "companion.json"))
	if err != nil {
		t.Fatal(err)
	}
	const runtimeName = "5c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee0.motchi-standalone-windows-x64.exe"
	return AssignmentTargetContext{
		TrustedNow: time.Date(2026, 12, 1, 12, 0, 0, 0, time.UTC), VerifiedTUFExpiry: tufExpiry.UTC(),
		Environment: "test", Channel: "dev",
		RuntimeTarget:           TargetIdentity{Name: runtimeName, SHA256: "5c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee0", Length: 5242880},
		RuntimePromotionOrdinal: 7, RuntimeSourceCommit: "f64da2c610f0cf197d626604ffb9cfb9ef2d14c8",
		VerifiedEvidenceSHA256: "052996f00b40a2b81dc0e7b47e3875f92566a59dc251a7309a81c9ae274dbad1",
		ChannelRoleName:        "dev", ChannelRoleVersion: 4,
		AssignmentTarget: TargetIdentity{
			Name: "dev/" + runtimeName + ".assignment.json", SHA256: digestBytes(assignment), Length: int64(len(assignment)),
		},
		AssignmentBytes: assignment,
	}
}

func TestAssignmentTargetCustomCorpus(t *testing.T) {
	tufExpiry := time.Date(2026, 12, 2, 12, 0, 0, 0, time.UTC)
	ctx := descriptorContext(t, tufExpiry)
	strictjson.RunCorpus(t, assignmentCustomFixtures, func(raw []byte) error {
		_, _, err := ValidateAssignmentTargetCustom(raw, ctx)
		return err
	})
}

func TestAssignmentTargetCustomEffectiveExpiry(t *testing.T) {
	tufExpiry := time.Date(2026, 12, 2, 12, 0, 0, 0, time.UTC)
	for _, tc := range []struct {
		name       string
		wantExpiry time.Time
	}{
		{"earlier applicability", time.Date(2026, 12, 1, 18, 0, 0, 0, time.UTC)},
		{"equal future TUF expiry", tufExpiry},
		{"later applicability", tufExpiry},
	} {
		t.Run(tc.name, func(t *testing.T) {
			raw, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "valid", map[string]string{
				"earlier applicability":   "applicability-earlier-than-tuf-expiry.json",
				"equal future TUF expiry": "equal-to-future-tuf-expiry.json",
				"later applicability":     "applicability-later-than-tuf-expiry.json",
			}[tc.name]))
			if err != nil {
				t.Fatal(err)
			}
			_, effective, err := ValidateAssignmentTargetCustom(raw, descriptorContext(t, tufExpiry))
			if err != nil {
				t.Fatal(err)
			}
			if !effective.Equal(tc.wantExpiry) {
				t.Fatalf("effective expiry = %s, want %s", effective, tc.wantExpiry)
			}
		})
	}
	ctx := descriptorContext(t, ctxTime(2026, 12, 2, 12, 0, 0))
	ctx.TrustedNow = ctx.VerifiedTUFExpiry
	raw, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "valid", "equal-to-future-tuf-expiry.json"))
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := ValidateAssignmentTargetCustom(raw, ctx); strictjson.Rule(err) != "expired" {
		t.Fatalf("TUF expiry equality error = %v, want expired", err)
	}
}

func ctxTime(year int, month time.Month, day, hour, minute, second int) time.Time {
	return time.Date(year, month, day, hour, minute, second, 0, time.UTC)
}

func TestAssignmentTargetCustomConsumerNeedsNoCompanionBody(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "valid", "equal-to-future-tuf-expiry.json"))
	if err != nil {
		t.Fatal(err)
	}
	ctx := descriptorContext(t, ctxTime(2026, 12, 2, 12, 0, 0))
	ctx.AssignmentBytes = nil
	ctx.VerifiedEvidenceSHA256 = ""
	if _, _, err := ValidateAssignmentTargetCustom(raw, ctx); err != nil {
		t.Fatalf("signed metadata-only validation failed: %v", err)
	}
}
func TestAssignmentTargetCustomBindsExactAssignmentBytes(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "valid", "equal-to-future-tuf-expiry.json"))
	if err != nil {
		t.Fatal(err)
	}
	ctx := descriptorContext(t, ctxTime(2026, 12, 2, 12, 0, 0))
	ctx.AssignmentBytes = append([]byte(nil), ctx.AssignmentBytes...)
	ctx.AssignmentBytes[len(ctx.AssignmentBytes)-2] ^= 1
	if _, _, err := ValidateAssignmentTargetCustom(raw, ctx); strictjson.Rule(err) != "invalid_value" {
		t.Fatalf("mutated companion bytes error = %v, want invalid_value", err)
	}
}

func TestAssignmentTargetCustomIsCoveredByDelegatedRoleSignature(t *testing.T) {
	ctx := descriptorContext(t, ctxTime(2026, 12, 2, 12, 0, 0))
	descriptor, err := os.ReadFile(filepath.Join(assignmentCustomFixtures, "valid", "equal-to-future-tuf-expiry.json"))
	if err != nil {
		t.Fatal(err)
	}
	public, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	key, err := metadata.KeyFromPublicKey(public)
	if err != nil {
		t.Fatal(err)
	}
	keyID, err := key.ID()
	if err != nil {
		t.Fatal(err)
	}
	signer, err := signature.LoadSigner(private, crypto.Hash(0))
	if err != nil {
		t.Fatal(err)
	}
	delegator := metadata.Targets(ctx.VerifiedTUFExpiry.Add(time.Hour))
	delegator.Signed.Delegations = &metadata.Delegations{
		Keys: map[string]*metadata.Key{keyID: key},
		Roles: []metadata.DelegatedRole{{Name: ctx.Channel, KeyIDs: []string{keyID}, Threshold: 1,
			Terminating: true, Paths: []string{ctx.Channel + "/*"}}},
	}
	channel := metadata.Targets(ctx.VerifiedTUFExpiry)
	channel.Signed.Version = ctx.ChannelRoleVersion
	runtimeDigest, err := hex.DecodeString(ctx.RuntimeTarget.SHA256)
	if err != nil {
		t.Fatal(err)
	}
	channel.Signed.Targets[ctx.Channel+"/"+ctx.RuntimeTarget.Name] = &metadata.TargetFiles{
		Length: ctx.RuntimeTarget.Length, Hashes: metadata.Hashes{"sha256": metadata.HexBytes(runtimeDigest)},
	}
	assignmentEntry, err := metadata.TargetFile().FromBytes(ctx.AssignmentTarget.Name, ctx.AssignmentBytes, "sha256")
	if err != nil {
		t.Fatal(err)
	}
	custom := json.RawMessage(descriptor)
	assignmentEntry.Custom = &custom
	channel.Signed.Targets[ctx.AssignmentTarget.Name] = assignmentEntry
	if _, err := channel.Sign(signer); err != nil {
		t.Fatal(err)
	}
	signed, err := channel.ToBytes(false)
	if err != nil {
		t.Fatal(err)
	}
	parsed := metadata.Targets()
	if _, err := parsed.FromBytes(signed); err != nil {
		t.Fatal(err)
	}
	if err := delegator.VerifyDelegate(ctx.Channel, parsed); err != nil {
		t.Fatalf("valid ephemeral delegated signature: %v", err)
	}
	entry := parsed.Signed.Targets[ctx.AssignmentTarget.Name]
	if entry == nil || entry.Custom == nil {
		t.Fatal("signed assignment companion target is missing custom metadata")
	}
	if _, _, err := ValidateAssignmentTargetCustom(*entry.Custom, ctx); err != nil {
		t.Fatalf("signed descriptor did not validate: %v", err)
	}

	tampered := strings.Replace(string(signed), "2026-12-02T12:00:00Z", "2026-12-03T12:00:00Z", 1)
	if tampered == string(signed) {
		t.Fatal("test descriptor timestamp was not found in serialized signed metadata")
	}
	mutated := metadata.Targets()
	if _, err := mutated.FromBytes([]byte(tampered)); err != nil {
		t.Fatal(err)
	}
	if err := delegator.VerifyDelegate(ctx.Channel, mutated); err == nil {
		t.Fatal("tampered applicability field retained delegated-role signature validity")
	}
}

func TestAssignmentRenewalVectors(t *testing.T) {
	base := AssignmentFloor{
		PromotionOrdinal: 7, AssignmentSHA256: "206e0d85f75b2293f3ef692eb64bc584c25405cbef426b0241804867e1c17c60",
		ApplicabilityExpiresAt: ctxTime(2026, 12, 2, 12, 0, 0), ChannelRoleVersion: 4,
	}
	changedDigest := base
	changedDigest.AssignmentSHA256 = "306e0d85f75b2293f3ef692eb64bc584c25405cbef426b0241804867e1c17c60"
	changedExpiry := base
	changedExpiry.ApplicabilityExpiresAt = ctxTime(2026, 12, 3, 12, 0, 0)
	changedRole := base
	changedRole.ChannelRoleVersion = 5
	rollback := base
	rollback.PromotionOrdinal = 6
	higher := changedDigest
	higher.PromotionOrdinal = 8
	higher.ChannelRoleVersion = 5
	higher.ApplicabilityExpiresAt = ctxTime(2026, 12, 3, 12, 0, 0)
	higherOrdinalSameExpiry := changedDigest
	higherOrdinalSameExpiry.PromotionOrdinal = 8
	higherOrdinalSameExpiry.ChannelRoleVersion = 5
	higherOrdinalSameExpiry.ApplicabilityExpiresAt = base.ApplicabilityExpiresAt
	higherWithoutRoleAdvance := changedDigest
	higherOrdinalSameCompanion := base
	higherOrdinalSameCompanion.PromotionOrdinal = 8
	higherOrdinalSameCompanion.ChannelRoleVersion = 5
	higherWithoutRoleAdvance.PromotionOrdinal = 8
	for _, tc := range []struct {
		name      string
		candidate AssignmentFloor
		wantError bool
	}{
		{"upstream freshness only, exact role and companion", base, false},
		{"same ordinal expiry extension", changedExpiry, true},
		{"same ordinal companion bytes changed", changedDigest, true},
		{"same ordinal delegated version changed", changedRole, true},
		{"lower ordinal rollback", rollback, true},
		{"higher ordinal expiry extension", higher, false},
		{"higher ordinal same expiry", higherOrdinalSameExpiry, false},
		{"higher ordinal without role advance", higherWithoutRoleAdvance, true},
		{"higher ordinal without new companion", higherOrdinalSameCompanion, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			err := CheckAssignmentRenewal(base, tc.candidate)
			if tc.wantError && strictjson.Rule(err) != "invalid_value" {
				t.Fatalf("renewal error = %v, want invalid_value", err)
			}
			if !tc.wantError && err != nil {
				t.Fatalf("renewal rejected: %v", err)
			}
		})
	}
}

func TestAssignmentTargetCustomSchemaShape(t *testing.T) {
	schemaPath := filepath.Join("..", "..", "..", "contracts", "artifact", "assignment-target-custom-v1.schema.json")
	raw, err := os.ReadFile(schemaPath)
	if err != nil {
		t.Fatal(err)
	}
	v, err := strictjson.Parse(raw, 16384, 12)
	if err != nil {
		t.Fatalf("schema JSON: %v", err)
	}
	root, err := strictjson.Object(v, "schema", []string{"$schema", "$id", "title", "description", "type", "additionalProperties", "required", "properties", "x-max-bytes", "x-max-depth"})
	if err != nil {
		t.Fatal(err)
	}
	if root["$id"] != "https://contracts.motchi.invalid/artifact/assignment-target-custom-v1.schema.json" ||
		root["additionalProperties"] != false {
		t.Fatalf("unexpected schema id or open root: %v", root["$id"])
	}
	props, ok := root["properties"].(map[string]any)
	if !ok {
		t.Fatal("schema properties is not an object")
	}
	motchi, ok := props["motchi"].(map[string]any)
	if !ok || motchi["additionalProperties"] != false {
		t.Fatal("schema motchi descriptor is absent or open")
	}
	motchiProps, ok := motchi["properties"].(map[string]any)
	if !ok {
		t.Fatal("schema motchi.properties is not an object")
	}
	for _, required := range []string{"schema", "kind", "environment", "channel", "assignmentTarget", "target", "promotionOrdinal", "sourceCommit", "evidenceSha256", "signedRole", "applicabilityExpiresAt"} {
		if _, ok := motchiProps[required]; !ok {
			t.Errorf("schema is missing required descriptor field %q", required)
		}
	}
	required, ok := motchi["required"].([]any)
	if !ok || len(required) != len(motchiProps) {
		t.Fatalf("schema required fields do not close over descriptor properties: %v", required)
	}
}
