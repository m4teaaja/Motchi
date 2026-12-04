package native_state

import (
	"context"
	"errors"
	"path/filepath"
	"testing"
	"time"

	releasepolicy "github.com/m4teaaja/Motchi/release/policy"
)

type transitionStoreClock struct{ now time.Time }

func (c transitionStoreClock) Now() time.Time { return c.now }

func TestAcceptanceTransitionsMatchReleasePolicyStore(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	baseRoles := transitionStoreRoles()
	target := transitionStoreTarget()
	custom := transitionStoreCustom()

	cases := []struct {
		name              string
		withApplicability bool
		initialOrdinal    int64
		candidateOrdinal  int64
		acceptedAhead     bool
		operation         transitionOperation
		wantRollback      bool
	}{
		{name: "Accept refreshes accepted-only channel role at same ordinal", operation: transitionAccept},
		{name: "Accept respects existing applicability floor", withApplicability: true, operation: transitionAccept, wantRollback: true},
		{name: "Accept refreshes role at ordinal 11 above lagging applicability floor at ordinal 10", withApplicability: true, initialOrdinal: 10, candidateOrdinal: 11, acceptedAhead: true, operation: transitionAccept},
		{name: "AcceptApplicable requires exact accepted channel role", operation: transitionAcceptApplicable, wantRollback: true},
		{name: "AcceptApplicable respects existing applicability identity", withApplicability: true, operation: transitionAcceptApplicable, wantRollback: true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			roles := baseRoles
			initialCustom := custom
			if tc.initialOrdinal != 0 {
				initialCustom.Promotion = tc.initialOrdinal
			}
			store := releasepolicy.Store{
				Path:        filepath.Join(t.TempDir(), "trust", "state.json"),
				Clock:       transitionStoreClock{now},
				ClockPolicy: releasepolicy.ClockPolicy{Earliest: now.Add(-time.Hour), Latest: now.Add(time.Hour)},
			}
			ctx := context.Background()
			root := roles.Root
			if err := store.Enroll(ctx, releasepolicy.Test, root); err != nil {
				t.Fatal(err)
			}
			if err := store.Accept(ctx, releasepolicy.Test, roles, target, initialCustom, now.Add(time.Hour)); err != nil {
				t.Fatal(err)
			}
			if tc.withApplicability {
				if err := store.AcceptApplicable(ctx, releasepolicy.Test, roles, target, initialCustom,
					transitionStoreApplicability(now, roles.Channel, target, initialCustom), now.Add(20*time.Minute)); err != nil {
					t.Fatal(err)
				}
			}
			if tc.acceptedAhead {
				aheadCustom := initialCustom
				aheadCustom.Promotion = 11
				aheadRoles := roles
				aheadRoles.Channel = transitionStoreIdentity(5, "f")
				if err := store.Accept(ctx, releasepolicy.Test, aheadRoles, target, aheadCustom, now.Add(time.Hour)); err != nil {
					t.Fatalf("seed accepted ordinal 11 above applicability floor 10: %v", err)
				}
				roles = aheadRoles
				initialCustom = aheadCustom
			}

			before, err := store.Snapshot(ctx)
			if err != nil {
				t.Fatal(err)
			}
			old := transitionStateFromStore(before)
			candidateRoles := roles
			candidateRoles.Channel = transitionStoreIdentity(roles.Channel.Version+1, "g")
			candidateCustom := initialCustom
			if tc.candidateOrdinal != 0 {
				candidateCustom.Promotion = tc.candidateOrdinal
			}
			candidate := cloneTransitionState(t, old)
			accepted := candidate.Accepted[string(releasepolicy.Dev)]
			accepted.Roles.Channel = toTransitionIdentity(candidateRoles.Channel)
			accepted.Ordinal = candidateCustom.Promotion
			candidate.Accepted[string(releasepolicy.Dev)] = accepted

			var writeErr error
			switch tc.operation {
			case transitionAccept:
				writeErr = store.Accept(ctx, releasepolicy.Test, candidateRoles, target, candidateCustom, now.Add(time.Hour))
			case transitionAcceptApplicable:
				app := transitionStoreApplicability(now, candidateRoles.Channel, target, candidateCustom)
				candidate.Applicable[string(releasepolicy.Dev)] = toTransitionApp(app, candidateRoles.Channel, target, candidateCustom)
				writeErr = store.AcceptApplicable(ctx, releasepolicy.Test, candidateRoles, target, candidateCustom, app, now.Add(20*time.Minute))
			default:
				t.Fatalf("unsupported operation %q", tc.operation)
			}

			gotRollback := errors.Is(writeErr, releasepolicy.ErrRollback)
			if tc.wantRollback != gotRollback || (writeErr != nil && !gotRollback) {
				t.Fatalf("real Store result = %v, want rollback=%t", writeErr, tc.wantRollback)
			}
			want := ""
			if tc.wantRollback {
				want = transitionRollback
			}
			if got := checkTransition(old, candidate, tc.operation); got != want {
				t.Fatalf("test checker result = %q, want %q (Store error %v)", got, want, writeErr)
			}
		})
	}
}

func transitionStoreRoles() releasepolicy.RoleFloors {
	return releasepolicy.RoleFloors{
		Root:      transitionStoreIdentity(1, "a"),
		Timestamp: transitionStoreIdentity(3, "b"),
		Snapshot:  transitionStoreIdentity(3, "c"),
		Targets:   transitionStoreIdentity(3, "d"),
		Channel:   transitionStoreIdentity(4, "e"),
	}
}

func transitionStoreIdentity(version int64, seed string) releasepolicy.MetadataIdentity {
	return releasepolicy.MetadataIdentity{Version: version, SHA256: releasepolicy.Digest([]byte(seed)), Length: int64(len(seed))}
}

func transitionStoreTarget() releasepolicy.TargetIdentity {
	digest := releasepolicy.Digest([]byte("runtime"))
	return releasepolicy.TargetIdentity{Name: digest + ".motchi-standalone-windows-x64.exe", SHA256: digest, Length: 7}
}

func transitionStoreCustom() releasepolicy.TargetCustom {
	return releasepolicy.TargetCustom{
		Schema: 1, Environment: releasepolicy.Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe",
		DisplayVersion: "1.0.0", Platform: "windows-x64", RuntimeABI: releasepolicy.RuntimeABI{Major: 1},
		Profiles: []string{"standalone-dev-windows-x64"}, Compatibility: releasepolicy.Compatibility{MinOSBuild: 22000},
		Channel: releasepolicy.Dev, Promotion: 1, SourceCommit: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
	}
}

func transitionStoreApplicability(now time.Time, role releasepolicy.MetadataIdentity,
	target releasepolicy.TargetIdentity, custom releasepolicy.TargetCustom) releasepolicy.Applicability {
	return releasepolicy.Applicability{
		AssignmentTarget: releasepolicy.AssignmentTargetIdentity{
			Name: string(custom.Channel) + "/" + target.Name + ".assignment.json", SHA256: releasepolicy.Digest([]byte("assignment")), Length: 10,
		},
		Target: target, Environment: custom.Environment, Channel: custom.Channel, Promotion: custom.Promotion,
		SourceCommit: custom.SourceCommit, EvidenceSHA256: releasepolicy.Digest([]byte("evidence")),
		ChannelRole: role, Expires: now.Add(30 * time.Minute),
	}
}

func transitionStateFromStore(state releasepolicy.State) transitionState {
	result := transitionState{
		Schema: 1, Environment: string(state.Environment), Root: toTransitionIdentity(state.Root), LastTrusted: state.LastTrustedNano,
		Accepted: make(map[string]acceptedRecord, len(state.Accepted)), Applicable: make(map[string]transitionApp, len(state.Applicable)),
	}
	for channel, accepted := range state.Accepted {
		result.Accepted[string(channel)] = acceptedRecord{
			Target: toTransitionTarget(accepted.Target), Ordinal: accepted.Promotion, Channel: string(accepted.Channel),
			Roles: transitionRoles{Root: toTransitionIdentity(accepted.Roles.Root), Timestamp: toTransitionIdentity(accepted.Roles.Timestamp),
				Snapshot: toTransitionIdentity(accepted.Roles.Snapshot), Targets: toTransitionIdentity(accepted.Roles.Targets),
				Channel: toTransitionIdentity(accepted.Roles.Channel)},
			AcceptedAt: accepted.AcceptedAtNano,
		}
	}
	for channel, applicable := range state.Applicable {
		result.Applicable[string(channel)] = transitionApp{
			Assignment: transitionTarget{Name: applicable.Assignment.Name, SHA256: applicable.Assignment.SHA256, Length: applicable.Assignment.Length},
			Target:     toTransitionTarget(applicable.Target), Ordinal: applicable.Promotion,
			Channel: toTransitionIdentity(applicable.ChannelRole), Expires: applicable.ExpiresAt,
		}
	}
	return result
}

func toTransitionIdentity(identity releasepolicy.MetadataIdentity) transitionIdentity {
	return transitionIdentity{Version: identity.Version, SHA256: identity.SHA256, Length: identity.Length}
}

func toTransitionTarget(target releasepolicy.TargetIdentity) transitionTarget {
	return transitionTarget{Name: target.Name, SHA256: target.SHA256, Length: target.Length}
}

func toTransitionApp(app releasepolicy.Applicability, role releasepolicy.MetadataIdentity,
	target releasepolicy.TargetIdentity, custom releasepolicy.TargetCustom) transitionApp {
	return transitionApp{
		Assignment: transitionTarget{Name: app.AssignmentTarget.Name, SHA256: app.AssignmentTarget.SHA256, Length: app.AssignmentTarget.Length},
		Target:     toTransitionTarget(target), Ordinal: custom.Promotion, Channel: toTransitionIdentity(role),
		Expires: app.Expires.UTC().Format("2006-01-02T15:04:05Z"),
	}
}
