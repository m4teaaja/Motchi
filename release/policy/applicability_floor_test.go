package releasepolicy

import (
	"context"
	"errors"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// S06 H4 regression for the applicability-specific comparison in
// checkApplicableFloor (state.go): a same-ordinal ApplicableAccepted.same
// mismatch must reject a replayed or altered descriptor while every role-floor
// check passes. The offer below reuses the exact stored role identities and the
// exact target, so the only input that differs is the applicability descriptor.
//
// Through releaseVerifier.Verify this cannot be isolated: a changed descriptor
// changes the channel role bytes, which the shared-role loop (state.go:365-367)
// and the accepted-channel floor (state.go:371-374) reject first. The check is
// reachable only through the exported store API, which is what this test calls.
func TestSameOrdinalApplicabilityReplayRejectedWithRoleFloorsIntact(t *testing.T) {
	now := time.Date(2026, 12, 5, 12, 0, 0, 0, time.UTC)
	store := Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: fixtureClock{now},
		ClockPolicy: ClockPolicy{Earliest: now.Add(-time.Hour), Latest: now.Add(48 * time.Hour), MaxRegression: 5 * time.Minute},
		Timeout:     15 * time.Second}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()

	root := MetadataIdentity{Version: 1, SHA256: Digest([]byte("h4-root")), Length: 7}
	payload := []byte("h4 synthetic runtime payload")
	digest := Digest(payload)
	target := TargetIdentity{Name: digest + ".motchi-standalone-windows-x64.exe", SHA256: digest, Length: int64(len(payload))}
	roles := RoleFloors{
		Root:      root,
		Timestamp: MetadataIdentity{Version: 2, SHA256: Digest([]byte("h4-timestamp")), Length: 11},
		Snapshot:  MetadataIdentity{Version: 2, SHA256: Digest([]byte("h4-snapshot")), Length: 13},
		Targets:   MetadataIdentity{Version: 2, SHA256: Digest([]byte("h4-targets")), Length: 17},
		Channel:   MetadataIdentity{Version: 2, SHA256: Digest([]byte("h4-dev-channel")), Length: 19},
	}
	custom := TargetCustom{Schema: 1, Environment: Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe",
		DisplayVersion: "1.0.0", Platform: "windows-x64", RuntimeABI: RuntimeABI{Major: 1},
		Profiles: []string{"standalone-dev-windows-x64"}, Compatibility: Compatibility{MinOSBuild: 22000},
		Channel: Dev, Promotion: 2, SourceCommit: strings.Repeat("a", 40)}
	body := []byte("h4 disposable assignment body")
	app := Applicability{
		AssignmentTarget: AssignmentTargetIdentity{Name: "dev/" + target.Name + ".assignment.json", SHA256: Digest(body), Length: int64(len(body))},
		Target:           target,
		Environment:      Test,
		Channel:          Dev,
		Promotion:        2,
		SourceCommit:     custom.SourceCommit,
		EvidenceSHA256:   Digest([]byte("h4 disposable evidence")),
		ChannelRole:      roles.Channel,
		Expires:          now.Add(30 * time.Minute),
	}
	if err := store.Enroll(ctx, Test, root); err != nil {
		t.Fatal(err)
	}
	if err := store.AcceptApplicable(ctx, Test, roles, target, custom, app, app.Expires); err != nil {
		t.Fatalf("baseline applicability did not commit: %v", err)
	}
	// Positive control: the identical offer passes every floor check, so a
	// rejection below can only come from the changed descriptor.
	if err := store.CheckApplicable(ctx, Test, roles, target, custom, app, app.Expires); err != nil {
		t.Fatalf("identical applicability was rejected, so the replay cases prove nothing: %v", err)
	}
	for _, tc := range []struct {
		name   string
		mutate func(*Applicability)
	}{
		{"same ordinal with a later expiry", func(a *Applicability) { a.Expires = a.Expires.Add(time.Minute) }},
		{"same ordinal with an earlier expiry", func(a *Applicability) { a.Expires = a.Expires.Add(-time.Minute) }},
		{"same ordinal with an altered assignment digest", func(a *Applicability) {
			a.AssignmentTarget.SHA256 = Digest([]byte("h4 altered assignment"))
		}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			replay := app
			tc.mutate(&replay)
			if err := store.CheckApplicable(ctx, Test, roles, target, custom, replay, replay.Expires); !errors.Is(err, ErrRollback) {
				t.Fatalf("altered applicability was not rejected by the applicability floor: %v", err)
			}
		})
	}
}
