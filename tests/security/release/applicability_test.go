package release_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

func assignmentDescriptor(target policy.TargetIdentity, roles policy.RoleFloors, c policy.TargetCustom,
	expiry time.Time) (policy.AssignmentTargetIdentity, policy.Applicability, []byte) {
	body := []byte("owned disposable assignment fixture")
	assignment := policy.AssignmentTargetIdentity{Name: string(c.Channel) + "/" + target.Name + ".assignment.json",
		SHA256: policy.Digest(body), Length: int64(len(body))}
	app := policy.Applicability{AssignmentTarget: assignment, Target: target, Environment: c.Environment,
		Channel: c.Channel, Promotion: c.Promotion, SourceCommit: c.SourceCommit,
		EvidenceSHA256: policy.Digest([]byte("owned disposable evidence fixture")),
		ChannelRole:    roles.Channel, Expires: expiry.UTC()}
	descriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
		Environment: c.Environment, Channel: c.Channel, AssignmentTarget: assignment, Target: target,
		PromotionOrdinal: c.Promotion, SourceCommit: c.SourceCommit, EvidenceSHA256: app.EvidenceSHA256,
		SignedRole:             policy.SignedRole{Role: c.Channel, Version: roles.Channel.Version},
		ApplicabilityExpiresAt: expiry.UTC().Format("2006-01-02T15:04:05Z")}
	raw, _ := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": descriptor})
	return assignment, app, raw
}

func TestValidateAssignmentCustomClosedBindings(t *testing.T) {
	target, c, h := identity(), custom(t), host()
	r := roles(1)
	assignment, app, valid := assignmentDescriptor(target, r, c, qaNow.Add(time.Hour))
	got, err := policy.ValidateAssignmentCustom(valid, assignment, target, c, r.Channel, h)
	if err != nil || got != app {
		t.Fatalf("valid descriptor mismatch: %+v, %v", got, err)
	}

	expiry := qaNow.Add(time.Hour).UTC().Format("2006-01-02T15:04:05Z")
	unknown := append(bytes.TrimSuffix(valid, []byte("}}")), []byte(`,"unexpected":true}}`)...)
	duplicate := bytes.Replace(valid, []byte(`"schema":1`), []byte(`"schema":1,"schema":1`), 1)
	wrongType := bytes.Replace(valid, []byte(`"applicabilityExpiresAt":"`+expiry+`"`), []byte(`"applicabilityExpiresAt":7`), 1)
	cases := []struct {
		name       string
		raw        []byte
		assignment policy.AssignmentTargetIdentity
		target     policy.TargetIdentity
		fields     policy.TargetCustom
		role       policy.MetadataIdentity
		host       policy.Host
	}{
		{name: "unknown field", raw: unknown, assignment: assignment, target: target, fields: c, role: r.Channel, host: h},
		{name: "duplicate field", raw: duplicate, assignment: assignment, target: target, fields: c, role: r.Channel, host: h},
		{name: "wrong type", raw: wrongType, assignment: assignment, target: target, fields: c, role: r.Channel, host: h},
		{name: "wrong outer target digest", raw: valid, assignment: policy.AssignmentTargetIdentity{Name: assignment.Name,
			SHA256: strings.Repeat("b", 64), Length: assignment.Length}, target: target, fields: c, role: r.Channel, host: h},
		{name: "wrong host environment", raw: valid, assignment: assignment, target: target, fields: c, role: r.Channel,
			host: policy.Host{Environment: policy.Staging, Channel: h.Channel, Profile: h.Profile, OSBuild: h.OSBuild, ABIMajor: h.ABIMajor, ABIMinor: h.ABIMinor}},
		{name: "wrong delegated role identity", raw: valid, assignment: assignment, target: target, fields: c,
			role: roleIdentity("other", r.Channel.Version), host: h},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := policy.ValidateAssignmentCustom(tc.raw, tc.assignment, tc.target, tc.fields, tc.role, tc.host); !errors.Is(err, policy.ErrInvalid) {
				t.Fatalf("want ErrInvalid, got %v", err)
			}
		})
	}
}

func TestApplicableStorePreflightPromotionAndMigration(t *testing.T) {
	s, clock := newStore(t)
	enroll(t, s)
	c := custom(t)
	target := identity()
	r1 := roles(1)
	assignment, app, _ := assignmentDescriptor(target, r1, c, qaNow.Add(time.Hour))
	if app.AssignmentTarget != assignment {
		t.Fatal("descriptor did not bind the exact assignment identity")
	}
	expires := qaNow.Add(time.Hour)
	before := fixture(t, s.Path)
	if err := s.CheckApplicable(context.Background(), policy.Test, r1, target, c, app, expires); err != nil {
		t.Fatalf("valid preflight: %v", err)
	}
	if got := fixture(t, s.Path); !bytes.Equal(before, got) {
		t.Fatal("read-only preflight changed state bytes")
	}
	if err := s.AcceptApplicable(context.Background(), policy.Test, r1, target, c, app, expires); err != nil {
		t.Fatalf("first applicable acceptance: %v", err)
	}
	state, err := s.Snapshot(context.Background())
	must(t, err)
	if state.Schema != 3 || state.Applicable[policy.Dev].Promotion != 1 ||
		state.Applicable[policy.Dev].ExpiresAt != expires.Format("2006-01-02T15:04:05Z") {
		t.Fatalf("applicability floor not persisted exactly: %+v", state.Applicable[policy.Dev])
	}

	// Freshness may advance while the same ordinal keeps the exact delegated
	// role, companion, target, and expiry.
	r2 := roles(2)
	r2.Channel = r1.Channel
	if err := s.CheckApplicable(context.Background(), policy.Test, r2, target, c, app, expires); err != nil {
		t.Fatalf("same-ordinal top-level freshness: %v", err)
	}
	if err := s.AcceptApplicable(context.Background(), policy.Test, r2, target, c, app, expires); err != nil {
		t.Fatalf("same-ordinal freshness commit: %v", err)
	}
	changed := app
	changed.Expires = expires.Add(time.Second)
	if err := s.CheckApplicable(context.Background(), policy.Test, r2, target, c, changed, changed.Expires); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("same ordinal extended applicability: %v", err)
	}
	badV1Roles := r2
	badV1Roles.Channel = roleIdentity("changed-dev", 2)
	before = fixture(t, s.Path)
	if err := s.Accept(context.Background(), policy.Test, badV1Roles, target, c, expires); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("V1 acceptance changed the same V2 ordinal's channel role: %v", err)
	}
	if got := fixture(t, s.Path); !bytes.Equal(before, got) {
		t.Fatal("rejected V1 role change altered the V2 state")
	}
	if err := s.Accept(context.Background(), policy.Test, r2, target, c, expires); err != nil {
		t.Fatalf("V1 exact same-ordinal acceptance: %v", err)
	}
	state, err = s.Snapshot(context.Background())
	must(t, err)
	if state.Applicable[policy.Dev].Promotion != 1 || state.Applicable[policy.Dev].ChannelRole != r1.Channel {
		t.Fatal("V1 acceptance erased the V2 floor")
	}

	// A higher ordinal requires a higher channel role version. After a later V1
	// acceptance, V2 cannot rebind that same ordinal to a new role identity.
	c2 := c
	c2.Promotion = 2
	r3 := roles(3)
	assignment2, app2, _ := assignmentDescriptor(target, r3, c2, qaNow.Add(2*time.Hour))
	app2.AssignmentTarget = assignment2
	expires2 := qaNow.Add(2 * time.Hour)
	if err := s.Accept(context.Background(), policy.Test, r3, target, c2, expires2); err != nil {
		t.Fatalf("higher V1 promotion: %v", err)
	}
	state, err = s.Snapshot(context.Background())
	must(t, err)
	if state.Applicable[policy.Dev].Promotion != 1 {
		t.Fatal("higher V1 promotion erased the older V2 floor")
	}
	changedRole := r3
	changedRole.Channel = roleIdentity("dev-changed", 4)
	app2.ChannelRole = changedRole.Channel
	if err := s.CheckApplicable(context.Background(), policy.Test, changedRole, target, c2, app2, expires2); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("V2 rebound an accepted ordinal to a different role: %v", err)
	}
	app2.ChannelRole = r3.Channel
	if err := s.CheckApplicable(context.Background(), policy.Test, r3, target, c2, app2, expires2); err != nil {
		t.Fatalf("V2 exact attachment to higher V1 ordinal: %v", err)
	}

	// A schema-2 state migrates in memory without synthesizing a V2 floor, and
	// the next successful transaction publishes schema 3.
	legacy := struct {
		Schema          int                                `json:"schema"`
		Environment     policy.Environment                 `json:"environment"`
		Root            policy.MetadataIdentity            `json:"root"`
		LastTrustedNano int64                              `json:"lastTrustedUnixNano"`
		Accepted        map[policy.Channel]policy.Accepted `json:"accepted"`
	}{Schema: 2, Environment: state.Environment, Root: state.Root, LastTrustedNano: state.LastTrustedNano,
		Accepted: state.Accepted}
	raw, err := json.Marshal(legacy)
	must(t, err)
	must(t, os.WriteFile(s.Path, raw, 0600))
	migrated, err := s.Snapshot(context.Background())
	must(t, err)
	if migrated.Schema != 3 || len(migrated.Applicable) != 0 || migrated.Accepted[policy.Dev].Promotion != 2 {
		t.Fatalf("schema-2 migration changed accepted floors: %+v", migrated)
	}
	if got := fixture(t, s.Path); !bytes.Equal(raw, got) {
		t.Fatal("read-only migration rewrote state")
	}
	c3 := c
	c3.Promotion = 3
	r4 := roles(4)
	if err := s.Accept(context.Background(), policy.Test, r4, target, c3, qaNow.Add(3*time.Hour)); err != nil {
		t.Fatalf("schema-2 migrated state transaction: %v", err)
	}
	final, err := s.Snapshot(context.Background())
	must(t, err)
	if final.Schema != 3 || final.Accepted[policy.Dev].Promotion != 3 || len(final.Applicable) != 0 {
		t.Fatalf("schema-3 publication after migration: %+v", final)
	}
	clock.t = qaNow
}

func TestApplicableStoreExpiryRecheckAndVersionFloors(t *testing.T) {
	s, clock := newStore(t)
	enroll(t, s)
	c := custom(t)
	target := identity()
	r := roles(1)
	_, app, _ := assignmentDescriptor(target, r, c, qaNow.Add(time.Second))
	expires := qaNow.Add(time.Second)
	before := fixture(t, s.Path)
	calls := 0
	s.Clock = clockFunc(func() time.Time {
		calls++
		if calls == 2 {
			return expires // expiry equality during pre-replacement recheck
		}
		return qaNow
	})
	if err := s.AcceptApplicable(context.Background(), policy.Test, r, target, c, app, expires); !errors.Is(err, policy.ErrExpired) || calls != 2 {
		t.Fatalf("expiry was not rechecked before replacement: calls=%d err=%v", calls, err)
	}
	if got := fixture(t, s.Path); !bytes.Equal(before, got) {
		t.Fatal("expiry recheck failure changed state")
	}

	s.Clock = clock
	if err := s.AcceptApplicable(context.Background(), policy.Test, r, target, c, app, expires); err != nil {
		t.Fatalf("first candidate: %v", err)
	}
	before = fixture(t, s.Path)
	c2 := c
	c2.Promotion = 2
	rSameRole := roles(2)
	rSameRole.Channel = r.Channel
	_, app2, _ := assignmentDescriptor(target, rSameRole, c2, qaNow.Add(time.Hour))
	if err := s.CheckApplicable(context.Background(), policy.Test, rSameRole, target, c2, app2, qaNow.Add(time.Hour)); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("higher promotion without newer channel role accepted: %v", err)
	}
	if got := fixture(t, s.Path); !bytes.Equal(before, got) {
		t.Fatal("rejected role-version increase changed state")
	}
}

func TestApplicableStateExpiryOutsideUnixNanoRange(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	c := custom(t)
	target := identity()
	r := roles(1)
	far := time.Date(9999, 12, 31, 23, 59, 59, 0, time.UTC)
	_, app, _ := assignmentDescriptor(target, r, c, far)
	if err := s.AcceptApplicable(context.Background(), policy.Test, r, target, c, app, far); err != nil {
		t.Fatalf("whole-second expiry outside UnixNano range: %v", err)
	}
	state, err := s.Snapshot(context.Background())
	must(t, err)
	if state.Applicable[policy.Dev].ExpiresAt != "9999-12-31T23:59:59Z" {
		t.Fatalf("expiry serialization lost contract precision: %s", state.Applicable[policy.Dev].ExpiresAt)
	}
}

func TestAssignmentCustomApprovedGoldenCorpus(t *testing.T) {
	root := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "assignment-target-custom")
	assignmentBody, err := os.ReadFile(filepath.Join(root, "companion.json"))
	must(t, err)
	target := policy.TargetIdentity{Name: "5c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee0.motchi-standalone-windows-x64.exe",
		SHA256: "5c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee05c0ffee0", Length: 5_242_880}
	custom := policy.TargetCustom{Schema: 1, Environment: policy.Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe",
		DisplayVersion: "0.1.0-dev.1", Platform: "windows-x64", RuntimeABI: policy.RuntimeABI{Major: 1},
		Profiles: []string{"standalone-dev-windows-x64"}, Compatibility: policy.Compatibility{MinOSBuild: 22000},
		Channel: policy.Dev, Promotion: 7, SourceCommit: "f64da2c610f0cf197d626604ffb9cfb9ef2d14c8"}
	role := policy.MetadataIdentity{Version: 4, Length: 1, SHA256: strings.Repeat("a", 64)}
	assignment := policy.AssignmentTargetIdentity{Name: "dev/" + target.Name + ".assignment.json",
		SHA256: policy.Digest(assignmentBody), Length: int64(len(assignmentBody))}
	host := policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64",
		OSBuild: 22631, ABIMajor: 1, ABIMinor: 0}
	trustedNow := time.Date(2026, 12, 1, 12, 0, 0, 0, time.UTC)
	entries, err := filepath.Glob(filepath.Join(root, "valid", "*.json"))
	must(t, err)
	for _, path := range entries {
		t.Run("valid/"+filepath.Base(path), func(t *testing.T) {
			raw, err := os.ReadFile(path)
			must(t, err)
			app, err := policy.ValidateAssignmentCustom(raw, assignment, target, custom, role, host)
			must(t, err)
			if err := policy.CheckExpiry(trustedNow, app.Expires); err != nil {
				t.Fatalf("approved valid expiry: %v", err)
			}
		})
	}
	entries, err = filepath.Glob(filepath.Join(root, "invalid", "*.json"))
	must(t, err)
	for _, path := range entries {
		name := filepath.Base(path)
		t.Run("invalid/"+name, func(t *testing.T) {
			raw, err := os.ReadFile(path)
			must(t, err)
			app, err := policy.ValidateAssignmentCustom(raw, assignment, target, custom, role, host)
			// The consumer deliberately has no assignment/evidence body input. The
			// provider-only evidence cross-binding case is checked by S07 activation.
			if strings.Contains(name, "evidence-digest-binding") {
				must(t, err)
				if expiryErr := policy.CheckExpiry(trustedNow, app.Expires); expiryErr != nil {
					t.Fatalf("provider-only valid expiry: %v", expiryErr)
				}
				return
			}
			if err == nil {
				if expiryErr := policy.CheckExpiry(trustedNow, app.Expires); expiryErr == nil {
					t.Fatal("S05 accepted an invalid signed descriptor vector")
				}
			}
		})
	}
}
