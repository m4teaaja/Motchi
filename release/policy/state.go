package releasepolicy

import (
	"context"
	"errors"
	"time"
)

const (
	stateSchema       = 3
	legacyStateSchema = 2
	MaxRootBytes      = 512_000
	MaxTimestampBytes = 16_384
	MaxSnapshotBytes  = 2_000_000
	MaxTargetsBytes   = 5_000_000
)

// MetadataIdentity identifies the exact authenticated TUF envelope.
type MetadataIdentity struct {
	Version int64  `json:"version"`
	SHA256  string `json:"sha256"`
	Length  int64  `json:"length"`
}

func (m MetadataIdentity) Valid(maxBytes int64) bool {
	return m.Version >= 1 && m.Version <= MaxRoleVersion &&
		m.Length >= 1 && m.Length <= maxBytes && hexDigestPattern.MatchString(m.SHA256)
}

// advances permits equal versions only when their complete identities match.
func (m MetadataIdentity) advances(old MetadataIdentity) bool {
	return m.Version > old.Version || m == old
}

type RoleFloors struct {
	Root      MetadataIdentity `json:"root"`
	Timestamp MetadataIdentity `json:"timestamp"`
	Snapshot  MetadataIdentity `json:"snapshot"`
	Targets   MetadataIdentity `json:"targets"`
	Channel   MetadataIdentity `json:"channel"`
}

// Valid reports whether all five role identities are in policy bounds.
func (r RoleFloors) Valid() bool {
	return r.Root.Valid(MaxRootBytes) && r.Timestamp.Valid(MaxTimestampBytes) &&
		r.Snapshot.Valid(MaxSnapshotBytes) && r.Targets.Valid(MaxTargetsBytes) &&
		r.Channel.Valid(MaxTargetsBytes)
}

func (r RoleFloors) advancesShared(old RoleFloors) bool {
	return r.Root.advances(old.Root) && r.Timestamp.advances(old.Timestamp) &&
		r.Snapshot.advances(old.Snapshot) && r.Targets.advances(old.Targets)
}

type Accepted struct {
	Target         TargetIdentity `json:"target"`
	Promotion      int64          `json:"promotionOrdinal"`
	Channel        Channel        `json:"channel"`
	Roles          RoleFloors     `json:"roles"`
	AcceptedAtNano int64          `json:"acceptedAtUnixNano"`
}

// ApplicableAccepted persists the extra V2 release binding without changing
// the existing channel floor semantics. Top-level freshness roles may renew
// at the same ordinal; the delegated channel role and exact pair may not.
type ApplicableAccepted struct {
	Assignment  AssignmentTargetIdentity `json:"assignmentTarget"`
	Target      TargetIdentity           `json:"target"`
	Promotion   int64                    `json:"promotionOrdinal"`
	ChannelRole MetadataIdentity         `json:"channelRole"`
	ExpiresAt   string                   `json:"applicabilityExpiresAt"`
}

func (a ApplicableAccepted) valid() bool {
	return hexDigestPattern.MatchString(a.Assignment.SHA256) &&
		a.Assignment.Length >= 1 && a.Assignment.Length <= MaxAssignmentBytes &&
		targetIdentityValid(a.Target) && validOrdinal(a.Promotion) &&
		a.ChannelRole.Valid(MaxTargetsBytes) && validApplicabilityTime(a.ExpiresAt)
}

func (a ApplicableAccepted) same(app Applicability) bool {
	return a.Assignment == app.AssignmentTarget && a.Target == app.Target &&
		a.Promotion == app.Promotion && a.ChannelRole == app.ChannelRole &&
		a.ExpiresAt == app.Expires.UTC().Format("2006-01-02T15:04:05Z")
}

type State struct {
	Schema          int                            `json:"schema"`
	Environment     Environment                    `json:"environment"`
	Root            MetadataIdentity               `json:"root"`
	LastTrustedNano int64                          `json:"lastTrustedUnixNano"`
	Accepted        map[Channel]Accepted           `json:"accepted"`
	Applicable      map[Channel]ApplicableAccepted `json:"applicability"`
}

func (st State) valid(clock ClockPolicy) bool {
	if st.Schema != stateSchema || !validEnvironment(st.Environment) || !st.Root.Valid(MaxRootBytes) ||
		!clock.allows(time.Unix(0, st.LastTrustedNano)) || st.Accepted == nil || st.Applicable == nil {
		return false
	}
	for ch, a := range st.Accepted {
		if !validChannel(ch) || ch != a.Channel || !validOrdinal(a.Promotion) || !targetIdentityValid(a.Target) ||
			!a.Roles.Valid() || !st.Root.advances(a.Roles.Root) || a.AcceptedAtNano > st.LastTrustedNano ||
			!clock.allows(time.Unix(0, a.AcceptedAtNano)) {
			return false
		}
		for _, b := range st.Accepted {
			// Each coexisting graph must be ordered consistently with the
			// others. Equal shared-role versions must bind the same bytes.
			if !a.Roles.advancesShared(b.Roles) && !b.Roles.advancesShared(a.Roles) {
				return false
			}
		}
	}
	for ch, a := range st.Applicable {
		accepted, ok := st.Accepted[ch]
		if !ok || !validChannel(ch) || !a.valid() ||
			a.Assignment.Name != string(ch)+"/"+a.Target.Name+".assignment.json" ||
			a.Promotion > accepted.Promotion ||
			a.ChannelRole.Version > accepted.Roles.Channel.Version ||
			!accepted.Roles.Channel.advances(a.ChannelRole) {
			return false
		}
		if a.Promotion == accepted.Promotion &&
			(a.Target != accepted.Target || a.ChannelRole != accepted.Roles.Channel) {
			return false
		}
	}
	return true
}

// legacyState is the exact schema-2 shape. It is decoded separately so a
// missing V2 floor cannot be confused with a malformed schema-3 record.
type legacyState struct {
	Schema          int                  `json:"schema"`
	Environment     Environment          `json:"environment"`
	Root            MetadataIdentity     `json:"root"`
	LastTrustedNano int64                `json:"lastTrustedUnixNano"`
	Accepted        map[Channel]Accepted `json:"accepted"`
}

func (old legacyState) upgrade(clock ClockPolicy) (State, bool) {
	st := State{Schema: stateSchema, Environment: old.Environment, Root: old.Root,
		LastTrustedNano: old.LastTrustedNano, Accepted: old.Accepted,
		Applicable: make(map[Channel]ApplicableAccepted)}
	return st, old.Schema == legacyStateSchema && st.valid(clock)
}

// Clock provides the verifier's time source.
type Clock interface{ Now() time.Time }
type SystemClock struct{}

func (SystemClock) Now() time.Time { return time.Now() }

// ClockPolicy is required. Earliest and Latest are inclusive UTC plausibility
// bounds. MaxRegression is inclusive and applies only to the persisted clock
// floor. It never extends a TUF metadata expiration.
type ClockPolicy struct {
	Earliest      time.Time
	Latest        time.Time
	MaxRegression time.Duration
}

func (p ClockPolicy) Valid() bool {
	return !p.Earliest.Before(time.Unix(0, 1)) && p.Latest.After(p.Earliest) &&
		!p.Latest.After(time.Unix(0, 1<<63-1)) && p.MaxRegression >= 0 &&
		p.MaxRegression < p.Latest.Sub(p.Earliest)
}

func (p ClockPolicy) allows(now time.Time) bool {
	return !now.Before(p.Earliest) && !now.After(p.Latest)
}

// Check validates current time and returns an effective time that never
// moves backwards from the persisted floor, including within allowed skew.
func (p ClockPolicy) Check(now time.Time, lastTrustedNano int64) (time.Time, error) {
	if !p.Valid() || !p.allows(now) {
		return time.Time{}, ErrClock
	}
	if lastTrustedNano != 0 {
		floor := time.Unix(0, lastTrustedNano)
		if !p.allows(floor) || floor.Sub(now) > p.MaxRegression {
			return time.Time{}, ErrClock
		}
		if now.Before(floor) {
			now = floor
		}
	}
	return now.UTC(), nil
}

// Store is scoped to standalone QA state on a private local directory.
type Store struct {
	Path        string
	Clock       Clock
	ClockPolicy ClockPolicy
	Timeout     time.Duration
}

// Enroll creates trust state exactly once for an independently approved root.
func (s Store) Enroll(ctx context.Context, environment Environment, root MetadataIdentity) error {
	if !validEnvironment(environment) || !root.Valid(MaxRootBytes) {
		return ErrInvalid
	}
	return s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		now, err := s.ClockPolicy.Check(s.Clock.Now(), 0)
		if err != nil {
			return err
		}
		if _, err = readState(ctx, dir, name, s.ClockPolicy); !errors.Is(err, ErrStateMissing) {
			if err == nil {
				return ErrStateExists
			}
			return err
		}
		st := State{Schema: stateSchema, Environment: environment,
			Root: root, LastTrustedNano: now.UnixNano(), Accepted: map[Channel]Accepted{},
			Applicable: map[Channel]ApplicableAccepted{}}
		return writeState(ctx, dir, name, st, func() error {
			_, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
			return err
		})
	})
}

// Accept advances authenticated metadata floors and the channel's accepted
// artifact identity. The caller must verify metadata and exact target bytes.
// expires is the earliest expiry of all metadata in the authenticated chain.
func (s Store) Accept(ctx context.Context, environment Environment, roles RoleFloors, target TargetIdentity, custom TargetCustom, expires time.Time) error {
	if !custom.valid() || custom.Environment != environment || !roles.Valid() || !targetIdentityValid(target) {
		return ErrInvalid
	}
	return s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		st, err := readState(ctx, dir, name, s.ClockPolicy)
		if err != nil {
			return err
		}
		if st.Environment != environment {
			return ErrInvalid
		}
		now, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
		if err != nil {
			return err
		}
		if err := CheckExpiry(now, expires); err != nil {
			return err
		}
		if roles.Root != st.Root {
			return ErrRollback
		}
		for _, old := range st.Accepted {
			if !roles.advancesShared(old.Roles) {
				return ErrRollback
			}
		}
		if old, exists := st.Accepted[custom.Channel]; exists &&
			(custom.Promotion < old.Promotion || !roles.Channel.advances(old.Roles.Channel) ||
				(custom.Promotion == old.Promotion && target != old.Target) ||
				(custom.Promotion > old.Promotion && roles.Channel.Version <= old.Roles.Channel.Version)) {
			return ErrRollback
		}
		if floor, exists := st.Applicable[custom.Channel]; exists &&
			(custom.Promotion < floor.Promotion ||
				(custom.Promotion == floor.Promotion && (target != floor.Target || roles.Channel != floor.ChannelRole)) ||
				(custom.Promotion > floor.Promotion && roles.Channel.Version <= floor.ChannelRole.Version)) {
			return ErrRollback
		}
		st.LastTrustedNano = now.UnixNano()
		st.Accepted[custom.Channel] = Accepted{Target: target, Promotion: custom.Promotion,
			Channel: custom.Channel, Roles: roles, AcceptedAtNano: now.UnixNano()}
		return writeState(ctx, dir, name, st, func() error {
			effective, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
			if err != nil {
				return err
			}
			return CheckExpiry(effective, expires)
		})
	})
}

// CheckApplicable is a read-only locked preflight. It is called after the
// complete signed metadata graph is verified and before the runtime target
// route is requested.
func (s Store) CheckApplicable(ctx context.Context, environment Environment, roles RoleFloors,
	target TargetIdentity, custom TargetCustom, app Applicability, expires time.Time) error {
	if !applicableCandidateValid(environment, roles, target, custom, app, expires) {
		return ErrInvalid
	}
	return s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		st, err := readState(ctx, dir, name, s.ClockPolicy)
		if err != nil {
			return err
		}
		if st.Environment != environment {
			return ErrInvalid
		}
		now, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
		if err != nil {
			return err
		}
		if err = CheckExpiry(now, expires); err != nil {
			return err
		}
		return checkApplicableFloor(st, roles, target, custom, app)
	})
}

// AcceptApplicable commits the signed applicability floor only after the
// caller has verified the exact runtime payload. State and time are reread
// under the same lock used for the atomic publication.
func (s Store) AcceptApplicable(ctx context.Context, environment Environment, roles RoleFloors,
	target TargetIdentity, custom TargetCustom, app Applicability, expires time.Time) error {
	if !applicableCandidateValid(environment, roles, target, custom, app, expires) {
		return ErrInvalid
	}
	return s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		st, err := readState(ctx, dir, name, s.ClockPolicy)
		if err != nil {
			return err
		}
		if st.Environment != environment {
			return ErrInvalid
		}
		now, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
		if err != nil {
			return err
		}
		if err = CheckExpiry(now, expires); err != nil {
			return err
		}
		if err = checkApplicableFloor(st, roles, target, custom, app); err != nil {
			return err
		}
		st.LastTrustedNano = now.UnixNano()
		st.Accepted[custom.Channel] = Accepted{Target: target, Promotion: custom.Promotion,
			Channel: custom.Channel, Roles: roles, AcceptedAtNano: now.UnixNano()}
		st.Applicable[custom.Channel] = ApplicableAccepted{Assignment: app.AssignmentTarget,
			Target: target, Promotion: custom.Promotion, ChannelRole: roles.Channel,
			ExpiresAt: app.Expires.UTC().Format("2006-01-02T15:04:05Z")}
		return writeState(ctx, dir, name, st, func() error {
			effective, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
			if err != nil {
				return err
			}
			return CheckExpiry(effective, expires)
		})
	})
}

func applicableCandidateValid(environment Environment, roles RoleFloors, target TargetIdentity,
	custom TargetCustom, app Applicability, expires time.Time) bool {
	return custom.valid() && custom.Environment == environment && roles.Valid() &&
		targetIdentityValid(target) && app.Environment == environment && app.Channel == custom.Channel &&
		app.Target == target && app.Promotion == custom.Promotion && app.SourceCommit == custom.SourceCommit &&
		hexDigestPattern.MatchString(app.EvidenceSHA256) && app.ChannelRole == roles.Channel &&
		validAssignmentTarget(app.AssignmentTarget, app.Channel, target) && !app.Expires.IsZero() &&
		!expires.IsZero() && !expires.After(app.Expires)
}

func checkApplicableFloor(st State, roles RoleFloors, target TargetIdentity,
	custom TargetCustom, app Applicability) error {
	if roles.Root != st.Root {
		return ErrRollback
	}
	for _, old := range st.Accepted {
		if !roles.advancesShared(old.Roles) {
			return ErrRollback
		}
	}
	if old, exists := st.Accepted[custom.Channel]; exists {
		if custom.Promotion < old.Promotion || !roles.Channel.advances(old.Roles.Channel) ||
			custom.Promotion == old.Promotion && (target != old.Target || roles.Channel != old.Roles.Channel) ||
			custom.Promotion > old.Promotion && roles.Channel.Version <= old.Roles.Channel.Version {
			return ErrRollback
		}
	}
	if old, exists := st.Applicable[custom.Channel]; exists {
		if custom.Promotion < old.Promotion ||
			custom.Promotion == old.Promotion && !old.same(app) {
			return ErrRollback
		}
		if custom.Promotion > old.Promotion && roles.Channel.Version <= old.ChannelRole.Version {
			return ErrRollback
		}
	} else if old, exists := st.Accepted[custom.Channel]; exists && custom.Promotion == old.Promotion {
		// A first V2 acceptance may attach to an existing V1 ordinal only when
		// it is the exact target and the exact authenticated channel role.
		if target != old.Target || roles.Channel != old.Roles.Channel {
			return ErrRollback
		}
	}
	return nil
}

var ErrExpired = errors.New("release metadata expired")

// CheckExpiry treats the expiry instant itself as expired.
func CheckExpiry(now, expires time.Time) error {
	if now.IsZero() || !now.Before(expires) {
		return ErrExpired
	}
	return nil
}

// RotateRoot commits one consecutive root transition after provider
// authentication against both the old and new root thresholds.
func (s Store) RotateRoot(ctx context.Context, environment Environment, previous, next MetadataIdentity) error {
	if !validEnvironment(environment) || !previous.Valid(MaxRootBytes) ||
		!next.Valid(MaxRootBytes) || previous.SHA256 == next.SHA256 {
		return ErrInvalid
	}
	return s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		st, err := readState(ctx, dir, name, s.ClockPolicy)
		if err != nil {
			return err
		}
		if st.Environment != environment {
			return ErrInvalid
		}
		if st.Root != previous || next.Version != st.Root.Version+1 {
			return ErrRollback
		}
		now, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
		if err != nil {
			return err
		}
		st.Root = next
		st.LastTrustedNano = now.UnixNano()
		return writeState(ctx, dir, name, st, func() error {
			_, err := s.ClockPolicy.Check(s.Clock.Now(), st.LastTrustedNano)
			return err
		})
	})
}

func (s Store) Snapshot(ctx context.Context) (State, error) {
	var out State
	err := s.withLock(ctx, func(ctx context.Context, dir *stateDirectory, name string) error {
		var err error
		out, err = readState(ctx, dir, name, s.ClockPolicy)
		return err
	})
	return out, err
}
