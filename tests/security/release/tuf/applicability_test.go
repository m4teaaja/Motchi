package tuf_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"os"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

const assignmentBody = "disposable signed assignment fixture"

func applicableOptions(expiry time.Time) repositoryOptions {
	return repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
		applicabilityExpires: expiry}
}

func descriptorJSON(t *testing.T, r repository, channelVersion int64, expiry time.Time) []byte {
	t.Helper()
	d := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
		Environment: policy.Test, Channel: policy.Dev, AssignmentTarget: r.assignment,
		Target:           policy.TargetIdentity{Name: r.name, SHA256: policy.Digest(r.target), Length: int64(len(r.target))},
		PromotionOrdinal: 1, SourceCommit: strings.Repeat("a", 40),
		EvidenceSHA256:         policy.Digest([]byte("disposable evidence fixture")),
		SignedRole:             policy.SignedRole{Role: policy.Dev, Version: channelVersion},
		ApplicabilityExpiresAt: expiry.UTC().Format("2006-01-02T15:04:05Z")}
	raw, err := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": d})
	must(t, err)
	return raw
}

func verifyApplicable(t *testing.T, r repository) (tuf.VerifiedTarget, error) {
	t.Helper()
	return tuf.VerifyApplicable(r.root, r.bundle, host(), r.name, now)
}

func TestSignedApplicabilityExpiryAndFreshness(t *testing.T) {
	keys := fixtureKeys(t)
	for _, tc := range []struct {
		name       string
		roleExpiry time.Time
		appExpiry  time.Time
		wantExpiry time.Time
	}{
		{"applicability earlier than TUF", now.Add(time.Hour), now.Add(30 * time.Minute), now.Add(30 * time.Minute)},
		{"applicability later than TUF", now.Add(time.Hour), now.Add(2 * time.Hour), now.Add(time.Hour)},
		{"equal future expiries", now.Add(time.Hour), now.Add(time.Hour), now.Add(time.Hour)},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1,
				expires: tc.roleExpiry, includeApplicability: true, applicabilityExpires: tc.appExpiry})
			p := newPipeline(t, r.root)
			verified, err := verifyApplicable(t, r)
			must(t, err)
			if !verified.Expires.Equal(tc.wantExpiry) || !verified.Applicability.Expires.Equal(tc.appExpiry) {
				t.Fatalf("effective/applicability expiry = %s/%s, want %s/%s", verified.Expires,
					verified.Applicability.Expires, tc.wantExpiry, tc.appExpiry)
			}
			before, err := os.ReadFile(p.store.Path)
			must(t, err)
			must(t, p.tryApplicable(r))
			if p.targetRequests != 1 || p.launches != 1 {
				t.Fatalf("target requests/acceptance = %d/%d, want 1/1", p.targetRequests, p.launches)
			}
			if bytes.Equal(before, mustRead(t, p.store.Path)) {
				t.Fatal("accepted applicability did not persist its floor")
			}
		})
	}

	t.Run("same ordinal freshness only advances top-level roles", func(t *testing.T) {
		base := makeRepository(t, keys, applicableOptions(now.Add(30*time.Minute)))
		p := newPipeline(t, base.root)
		must(t, p.tryApplicable(base))
		options := repositoryOptions{version: 2, channelVersion: 1, ordinal: 1,
			includeApplicability: true, applicabilityExpires: now.Add(30 * time.Minute)}
		renewed := makeRepository(t, keys, options)
		if !bytes.Equal(base.bundle.Channel, renewed.bundle.Channel) {
			t.Fatal("channel role changed during a top-level freshness renewal")
		}
		must(t, p.tryApplicable(renewed))
		if p.targetRequests != 2 || p.launches != 2 {
			t.Fatalf("renewal requests/acceptance = %d/%d", p.targetRequests, p.launches)
		}
	})

	t.Run("first V2 acceptance attaches only to the exact V1 identity", func(t *testing.T) {
		r := makeRepository(t, keys, applicableOptions(now.Add(30*time.Minute)))
		p := newPipeline(t, r.root)
		must(t, p.tryRepository(r))
		must(t, p.tryApplicable(r))
		state, err := p.store.Snapshot(context.Background())
		must(t, err)
		if state.Applicable[policy.Dev].Promotion != 1 || state.Applicable[policy.Dev].ChannelRole != state.Accepted[policy.Dev].Roles.Channel {
			t.Fatalf("V2 floor was not attached to the exact V1 role: %+v", state.Applicable[policy.Dev])
		}
	})
}

func TestSignedApplicabilityRejectsBeforeTargetRequest(t *testing.T) {
	keys := fixtureKeys(t)
	cases := []struct {
		name  string
		opts  repositoryOptions
		phase string
		want  error
	}{
		{name: "missing descriptor", opts: repositoryOptions{version: 1, ordinal: 1}, phase: "assignment", want: policy.ErrInvalid},
		{name: "missing runtime target", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true, omitRuntime: true, applicabilityExpires: now.Add(30 * time.Minute)}, phase: "target", want: tuf.ErrTarget},
		{name: "noncanonical offset", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
			applicabilityExpires: now.Add(30 * time.Minute), mutateAssignmentCustom: func(d *policy.AssignmentTargetCustom) {
				d.ApplicabilityExpiresAt = "2026-11-29T13:30:00+01:00"
			}}, phase: "assignment-custom", want: policy.ErrInvalid},
		{name: "wrong runtime binding", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
			applicabilityExpires: now.Add(30 * time.Minute), mutateAssignmentCustom: func(d *policy.AssignmentTargetCustom) {
				d.Target.Name = strings.Repeat("b", 64) + ".exe"
			}}, phase: "assignment-custom", want: policy.ErrInvalid},
		{name: "wrong signed role version", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
			applicabilityExpires: now.Add(30 * time.Minute), mutateAssignmentCustom: func(d *policy.AssignmentTargetCustom) {
				d.SignedRole.Version = 2
			}}, phase: "assignment-custom", want: policy.ErrInvalid},
		{name: "expired applicability", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
			applicabilityExpires: now.Add(-time.Second)}, phase: "applicability", want: policy.ErrExpired},
		{name: "expiry equality", opts: repositoryOptions{version: 1, ordinal: 1, includeApplicability: true,
			applicabilityExpires: now}, phase: "applicability", want: policy.ErrExpired},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			r := makeRepository(t, keys, tc.opts)
			p := newPipeline(t, r.root)
			err := p.tryApplicable(r)
			if !errors.Is(err, tc.want) || !strings.HasPrefix(err.Error(), "TUF "+tc.phase+":") {
				t.Fatalf("want TUF %s: %v, got %v", tc.phase, tc.want, err)
			}
			if p.targetRequests != 0 || p.launches != 0 {
				t.Fatalf("rejected metadata reached target/launch: %d/%d", p.targetRequests, p.launches)
			}
			state, stateErr := p.store.Snapshot(context.Background())
			must(t, stateErr)
			if len(state.Accepted) != 0 || len(state.Applicable) != 0 {
				t.Fatalf("rejected metadata changed trust state: %+v", state)
			}
		})
	}
}
func TestSignedApplicabilityRollbackBeforeTargetRequest(t *testing.T) {
	keys := fixtureKeys(t)
	base := makeRepository(t, keys, repositoryOptions{version: 2, ordinal: 2,
		includeApplicability: true, applicabilityExpires: now.Add(30 * time.Minute)})
	p := newPipeline(t, base.root)
	must(t, p.tryApplicable(base))
	before := mustRead(t, p.store.Path)
	cases := []struct {
		name string
		r    repository
	}{
		{name: "lower ordinal", r: makeRepository(t, keys, repositoryOptions{version: 3, ordinal: 1,
			includeApplicability: true, applicabilityExpires: now.Add(30 * time.Minute)})},
		{name: "same ordinal changed expiry", r: makeRepository(t, keys, repositoryOptions{version: 2, ordinal: 2,
			includeApplicability: true, applicabilityExpires: now.Add(31 * time.Minute)})},
		{name: "same ordinal channel role changed", r: makeRepository(t, keys, repositoryOptions{version: 3, channelVersion: 2, ordinal: 2,
			includeApplicability: true, applicabilityExpires: now.Add(30 * time.Minute),
			mutateAssignmentCustom: func(d *policy.AssignmentTargetCustom) {
				d.EvidenceSHA256 = strings.Repeat("b", 64)
			}})},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			p.launches = 0
			err := p.tryApplicable(tc.r)
			if !errors.Is(err, policy.ErrRollback) {
				t.Fatalf("want ErrRollback, got %v", err)
			}
			if p.targetRequests != 1 || p.launches != 0 {
				t.Fatalf("rollback reached target/launch: %d/%d", p.targetRequests, p.launches)
			}
			if got := mustRead(t, p.store.Path); !bytes.Equal(before, got) {
				t.Fatal("rollback altered accepted state")
			}
		})
	}
}
func mustRead(t *testing.T, path string) []byte {
	t.Helper()
	b, err := os.ReadFile(path)
	must(t, err)
	return b
}
