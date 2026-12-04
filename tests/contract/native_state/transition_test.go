package native_state

import (
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

type transitionState struct {
	Schema      int                       `json:"schema"`
	Environment string                    `json:"environment"`
	Root        transitionIdentity        `json:"root"`
	LastTrusted int64                     `json:"lastTrustedUnixNano"`
	Accepted    map[string]acceptedRecord `json:"accepted"`
	Applicable  map[string]transitionApp  `json:"applicability"`
}

type transitionIdentity struct {
	Version int64  `json:"version"`
	SHA256  string `json:"sha256"`
	Length  int64  `json:"length"`
}

type transitionTarget struct {
	Name   string `json:"name"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

type transitionRoles struct {
	Root      transitionIdentity `json:"root"`
	Timestamp transitionIdentity `json:"timestamp"`
	Snapshot  transitionIdentity `json:"snapshot"`
	Targets   transitionIdentity `json:"targets"`
	Channel   transitionIdentity `json:"channel"`
}

type acceptedRecord struct {
	Target     transitionTarget `json:"target"`
	Ordinal    int64            `json:"promotionOrdinal"`
	Channel    string           `json:"channel"`
	Roles      transitionRoles  `json:"roles"`
	AcceptedAt int64            `json:"acceptedAtUnixNano"`
}

type transitionApp struct {
	Assignment transitionTarget   `json:"assignmentTarget"`
	Target     transitionTarget   `json:"target"`
	Ordinal    int64              `json:"promotionOrdinal"`
	Channel    transitionIdentity `json:"channelRole"`
	Expires    string             `json:"applicabilityExpiresAt"`
}

type transitionOperation string

const (
	transitionAccept            transitionOperation = "Accept"
	transitionAcceptExpired     transitionOperation = "AcceptExpired"
	transitionAcceptApplicable  transitionOperation = "AcceptApplicable"
	transitionApplicableExpired transitionOperation = "AcceptApplicableExpired"
	transitionRotateRoot        transitionOperation = "RotateRoot"
	transitionRotateBadPrevious transitionOperation = "RotateRootWrongPrevious"
	transitionRollback                              = "ROLLBACK"
	transitionClockUntrusted                        = "CLOCK_UNTRUSTED"
	transitionInvalidInput                          = "INVALID_INPUT"
	transitionExpired                               = "EXPIRED"
	transitionBinding                               = "STATE_BINDING"
)

// checkTransition is a test-only model example of V1 transition rules.
// It proves neither Go-writer nor native-store behavior or persisted decoding.
func checkTransition(old, next transitionState, op transitionOperation) string {
	if old.Environment != next.Environment {
		return transitionBinding
	}
	if old.Schema != next.Schema {
		return transitionRollback
	}
	if next.LastTrusted < old.LastTrusted {
		return transitionClockUntrusted
	}
	if op == transitionAcceptExpired || op == transitionApplicableExpired {
		return transitionExpired
	}
	if op == transitionRotateRoot || op == transitionRotateBadPrevious {
		if op == transitionRotateBadPrevious || next.Root.Version != old.Root.Version+1 {
			return transitionRollback
		}
		if !validTransitionRoot(next.Root) || next.Root.SHA256 == old.Root.SHA256 {
			return transitionInvalidInput
		}
		if !reflect.DeepEqual(old.Accepted, next.Accepted) || !reflect.DeepEqual(old.Applicable, next.Applicable) {
			return transitionRollback
		}
		return ""
	}
	if op != transitionAccept && op != transitionAcceptApplicable || next.Root != old.Root {
		return transitionRollback
	}
	channel, candidate, ok := changedAccepted(old, next)
	if !ok || candidate.Channel != channel || candidate.Roles.Root != old.Root || candidate.AcceptedAt != next.LastTrusted {
		return transitionRollback
	}
	for _, floor := range old.Accepted {
		if !sharedRoleAdvances(candidate.Roles.Root, floor.Roles.Root) ||
			!sharedRoleAdvances(candidate.Roles.Timestamp, floor.Roles.Timestamp) ||
			!sharedRoleAdvances(candidate.Roles.Snapshot, floor.Roles.Snapshot) ||
			!sharedRoleAdvances(candidate.Roles.Targets, floor.Roles.Targets) {
			return transitionRollback
		}
	}
	if oldAccepted, exists := old.Accepted[channel]; exists {
		if candidate.Ordinal < oldAccepted.Ordinal || !channelRoleAdvances(candidate.Roles.Channel, oldAccepted.Roles.Channel) {
			return transitionRollback
		}
		if candidate.Ordinal == oldAccepted.Ordinal && candidate.Target != oldAccepted.Target {
			return transitionRollback
		}
		if op == transitionAcceptApplicable && candidate.Ordinal == oldAccepted.Ordinal &&
			candidate.Roles.Channel != oldAccepted.Roles.Channel {
			return transitionRollback
		}
		if candidate.Ordinal > oldAccepted.Ordinal && candidate.Roles.Channel.Version <= oldAccepted.Roles.Channel.Version {
			return transitionRollback
		}
	}
	for oldChannel, floor := range old.Applicable {
		if _, remains := next.Applicable[oldChannel]; !remains {
			return transitionRollback
		}
		if oldChannel != channel {
			continue
		}
		app := next.Applicable[channel]
		sameOrdinalMismatch := candidate.Ordinal == floor.Ordinal &&
			(op == transitionAccept && (candidate.Target != floor.Target || candidate.Roles.Channel != floor.Channel) ||
				op == transitionAcceptApplicable && app != floor)
		if candidate.Ordinal < floor.Ordinal || sameOrdinalMismatch ||
			(candidate.Ordinal > floor.Ordinal && candidate.Roles.Channel.Version <= floor.Channel.Version) {
			return transitionRollback
		}
	}
	for oldChannel, floor := range old.Accepted {
		if oldChannel != channel {
			if next.Accepted[oldChannel] != floor {
				return transitionRollback
			}
		} else if candidate.Ordinal < floor.Ordinal {
			return transitionRollback
		}
	}
	if op == transitionAccept {
		if !reflect.DeepEqual(old.Applicable, next.Applicable) {
			return transitionRollback
		}
		return ""
	}
	app, exists := next.Applicable[channel]
	if !exists || app.Target != candidate.Target || app.Ordinal != candidate.Ordinal || app.Channel != candidate.Roles.Channel {
		return transitionRollback
	}
	expires, err := time.Parse("2006-01-02T15:04:05Z", app.Expires)
	if err != nil || !time.Unix(0, next.LastTrusted).UTC().Before(expires) {
		return transitionExpired
	}
	if _, hadOldApp := old.Applicable[channel]; !hadOldApp {
		if oldAccepted, hadOldAccepted := old.Accepted[channel]; hadOldAccepted && candidate.Ordinal == oldAccepted.Ordinal &&
			(candidate.Target != oldAccepted.Target || candidate.Roles.Channel != oldAccepted.Roles.Channel) {
			return transitionRollback
		}
	}
	for oldChannel := range old.Applicable {
		if oldChannel != channel && next.Applicable[oldChannel] != old.Applicable[oldChannel] {
			return transitionRollback
		}
	}
	return ""
}

func changedAccepted(old, next transitionState) (string, acceptedRecord, bool) {
	if len(next.Accepted) < len(old.Accepted) {
		return "", acceptedRecord{}, false
	}
	changed := ""
	for channel, floor := range next.Accepted {
		if previous, exists := old.Accepted[channel]; exists && previous == floor {
			continue
		}
		if changed != "" {
			return "", acceptedRecord{}, false
		}
		changed = channel
	}
	candidate, exists := next.Accepted[changed]
	return changed, candidate, changed != "" && exists
}

func sharedRoleAdvances(next, old transitionIdentity) bool {
	return next.Version > old.Version || next == old
}

func channelRoleAdvances(next, old transitionIdentity) bool {
	return next.Version > old.Version || next == old
}

func validTransitionRoot(root transitionIdentity) bool {
	return root.Version >= 1 && root.Length >= 1 && root.Length <= 512000 && digestRE.MatchString(root.SHA256)
}

func TestStateV1Transitions(t *testing.T) {
	old := readTransitionFixture(t)
	withEveryChannel := cloneTransitionState(t, old)
	stable := withEveryChannel.Accepted["dev"]
	stable.Channel = "stable"
	stable.Roles.Timestamp = transitionIdentity{Version: 6, SHA256: digest('1'), Length: 470}
	withEveryChannel.Accepted["stable"] = stable

	t.Run("acceptance and rejection cases", func(t *testing.T) {
		newAccept := cloneTransitionState(t, old)
		updated := newAccept.Accepted["dev"]
		advanceShared(&updated, 6)
		newAccept.Accepted["dev"] = updated
		newAccept.LastTrusted++
		newAccept.Accepted["dev"] = withAcceptedAt(newAccept.Accepted["dev"], newAccept.LastTrusted)

		sameOrdinalApplicable := cloneTransitionState(t, old)
		appAccepted := sameOrdinalApplicable.Accepted["dev"]
		appAccepted.Roles.Timestamp = transitionIdentity{Version: 6, SHA256: digest('b'), Length: 470}
		sameOrdinalApplicable.LastTrusted++
		appAccepted.AcceptedAt = sameOrdinalApplicable.LastTrusted
		sameOrdinalApplicable.Accepted["dev"] = appAccepted

		newApplicable := cloneTransitionState(t, old)
		advancePromotion(&newApplicable, "dev", 5)

		newRoot := cloneTransitionState(t, withEveryChannel)
		newRoot.Root = transitionIdentity{Version: old.Root.Version + 1, SHA256: digest('2'), Length: old.Root.Length + 1}
		newRoot.LastTrusted++

		cases := []struct {
			name string
			old  transitionState
			next transitionState
			op   transitionOperation
			want string
		}{
			{name: "Accept advances", old: old, next: newAccept, op: transitionAccept},
			{name: "AcceptApplicable advances", old: old, next: newApplicable, op: transitionAcceptApplicable},
			{name: "RotateRoot preserves channel records", old: withEveryChannel, next: newRoot, op: transitionRotateRoot},
			{name: "environment binding mismatch", old: old, next: mutate(newAccept, func(s *transitionState) { s.Environment = "production" }), op: transitionAccept, want: transitionBinding},
			{name: "Accept metadata expiry is enforced", old: old, next: newAccept, op: transitionAcceptExpired, want: transitionExpired},
			{name: "AcceptApplicable metadata expiry is enforced", old: old, next: newApplicable, op: transitionApplicableExpired, want: transitionExpired},
			{name: "candidate root must equal current root", old: old, next: mutate(newAccept, func(s *transitionState) {
				s.Accepted["dev"] = withRoot(s.Accepted["dev"], transitionIdentity{Version: 2, SHA256: digest('2'), Length: 2829})
			}), op: transitionAccept, want: transitionRollback},
			{name: "shared floor compared with every accepted channel", old: withEveryChannel, next: mutate(newAccept, func(s *transitionState) { s.Accepted["dev"] = withSharedTimestamp(s.Accepted["dev"], 5) }), op: transitionAccept, want: transitionRollback},
			{name: "same-version shared identity must match", old: old, next: mutate(newAccept, func(s *transitionState) {
				s.Accepted["dev"] = withTimestampIdentity(s.Accepted["dev"], transitionIdentity{Version: 5, SHA256: digest('3'), Length: 469})
			}), op: transitionAccept, want: transitionRollback},
			{name: "ordinal cannot decrease", old: old, next: mutate(newApplicable, func(s *transitionState) { a := s.Accepted["dev"]; a.Ordinal = 6; s.Accepted["dev"] = a }), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "same ordinal target cannot change", old: old, next: mutate(newAccept, func(s *transitionState) {
				a := s.Accepted["dev"]
				a.Target = differentTarget(a.Target)
				s.Accepted["dev"] = a
			}), op: transitionAccept, want: transitionRollback},
			{name: "same ordinal delegated role cannot change", old: old, next: mutate(newAccept, func(s *transitionState) {
				a := s.Accepted["dev"]
				a.Roles.Channel = changedIdentity(a.Roles.Channel, 4)
				s.Accepted["dev"] = a
			}), op: transitionAccept, want: transitionRollback},
			{name: "same ordinal assignment target cannot change", old: old, next: mutate(sameOrdinalApplicable, func(s *transitionState) {
				a := s.Applicable["dev"]
				a.Assignment.SHA256 = digest('4')
				s.Applicable["dev"] = a
			}), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "same ordinal expiry cannot change", old: old, next: mutate(sameOrdinalApplicable, func(s *transitionState) {
				a := s.Applicable["dev"]
				a.Expires = "2026-12-30T12:30:00Z"
				s.Applicable["dev"] = a
			}), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "expired applicability rejected", old: old, next: mutate(newApplicable, func(s *transitionState) {
				a := s.Applicable["dev"]
				a.Expires = "1970-01-01T00:00:01Z"
				s.Applicable["dev"] = a
			}), op: transitionAcceptApplicable, want: transitionExpired},
			{name: "higher ordinal requires higher delegated role version", old: old, next: mutate(newApplicable, func(s *transitionState) {
				a := s.Accepted["dev"]
				a.Roles.Channel = changedIdentity(a.Roles.Channel, 4)
				s.Accepted["dev"] = a
				app := s.Applicable["dev"]
				app.Channel = a.Roles.Channel
				s.Applicable["dev"] = app
			}), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "time floor cannot decrease", old: old, next: mutate(newAccept, func(s *transitionState) {
				s.LastTrusted = old.LastTrusted - 1
				s.Accepted["dev"] = withAcceptedAt(s.Accepted["dev"], s.LastTrusted)
			}), op: transitionAccept, want: transitionClockUntrusted},
			{name: "AcceptApplicable writes both records", old: old, next: mutate(newApplicable, func(s *transitionState) { delete(s.Applicable, "dev") }), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "first applicability must be coupled to accepted record", old: withoutApplicability(t, old), next: mutate(sameOrdinalApplicable, func(s *transitionState) { delete(s.Applicable, "dev") }), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "accepted record cannot be removed", old: old, next: mutate(newAccept, func(s *transitionState) { delete(s.Accepted, "dev") }), op: transitionAccept, want: transitionRollback},
			{name: "no accepted channel record can be removed", old: withEveryChannel, next: mutate(newAccept, func(s *transitionState) { delete(s.Accepted, "stable") }), op: transitionAccept, want: transitionRollback},
			{name: "applicability record cannot be removed", old: old, next: mutate(newAccept, func(s *transitionState) { delete(s.Applicable, "dev") }), op: transitionAccept, want: transitionRollback},
			{name: "Accept cannot create applicability", old: old, next: mutate(newAccept, func(s *transitionState) { s.Applicable["stable"] = s.Applicable["dev"] }), op: transitionAccept, want: transitionRollback},
			{name: "first applicability at existing ordinal requires exact target", old: withoutApplicability(t, old), next: mutate(sameOrdinalApplicable, func(s *transitionState) {
				a := s.Applicable["dev"]
				a.Target = differentTarget(a.Target)
				s.Applicable["dev"] = a
			}), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "first applicability at existing ordinal requires exact role", old: withoutApplicability(t, old), next: mutate(sameOrdinalApplicable, func(s *transitionState) {
				a := s.Accepted["dev"]
				a.Roles.Channel = changedIdentity(a.Roles.Channel, 5)
				s.Accepted["dev"] = a
				app := s.Applicable["dev"]
				app.Channel = a.Roles.Channel
				s.Applicable["dev"] = app
			}), op: transitionAcceptApplicable, want: transitionRollback},
			{name: "root rotation must be consecutive", old: old, next: mutate(newRoot, func(s *transitionState) { s.Root.Version++ }), op: transitionRotateRoot, want: transitionRollback},
			{name: "root rotation previous root must match current", old: old, next: newRoot, op: transitionRotateBadPrevious, want: transitionRollback},
			{name: "root rotation time cannot decrease", old: old, next: mutate(newRoot, func(s *transitionState) { s.LastTrusted = old.LastTrusted - 1 }), op: transitionRotateRoot, want: transitionClockUntrusted},
			{name: "root rotation preserves accepted and applicability", old: old, next: mutate(newRoot, func(s *transitionState) { delete(s.Accepted, "dev") }), op: transitionRotateRoot, want: transitionRollback},
			{name: "root rotation preserves applicability", old: old, next: mutate(newRoot, func(s *transitionState) { delete(s.Applicable, "dev") }), op: transitionRotateRoot, want: transitionRollback},
			{name: "root rotation rejects invalid next root identity", old: old, next: mutate(newRoot, func(s *transitionState) { s.Root.Length = 0 }), op: transitionRotateRoot, want: transitionInvalidInput},
		}
		for _, tc := range cases {
			t.Run(tc.name, func(t *testing.T) {
				if got := checkTransition(tc.old, tc.next, tc.op); got != tc.want {
					t.Fatalf("category = %q, want %q", got, tc.want)
				}
			})
		}
	})
	t.Run("same ordinal expiry replacement reproduction", func(t *testing.T) {
		oldRaw, err := os.ReadFile(filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "valid", "populated.json"))
		if err != nil {
			t.Fatal(err)
		}
		candidate := cloneTransitionState(t, sameOrdinalState(t, old))
		app := candidate.Applicable["dev"]
		app.Expires = "2026-12-30T12:30:00Z"
		candidate.Applicable["dev"] = app
		newRaw := canonicalTransitionBytes(t, candidate)
		if err := validate(oldRaw, testClockBounds()); err != nil {
			t.Fatalf("old fixture does not load: %v", err)
		}
		if err := validate(newRaw, testClockBounds()); err != nil {
			t.Fatalf("new record does not load: %v", err)
		}
		if got := checkTransition(old, candidate, transitionAcceptApplicable); got != transitionRollback {
			t.Fatalf("transition category = %q, want %q", got, transitionRollback)
		}
	})
}

func readTransitionFixture(t *testing.T) transitionState {
	t.Helper()
	path := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "valid", "populated.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var state transitionState
	if err := json.Unmarshal(raw, &state); err != nil {
		t.Fatal(err)
	}
	return state
}

func cloneTransitionState(t *testing.T, state transitionState) transitionState {
	t.Helper()
	raw, err := json.Marshal(state)
	if err != nil {
		t.Fatal(err)
	}
	var clone transitionState
	if err := json.Unmarshal(raw, &clone); err != nil {
		t.Fatal(err)
	}
	return clone
}

func mutate(state transitionState, fn func(*transitionState)) transitionState {
	raw, _ := json.Marshal(state)
	var copy transitionState
	_ = json.Unmarshal(raw, &copy)
	fn(&copy)
	return copy
}

func withoutApplicability(t *testing.T, state transitionState) transitionState {
	state = cloneTransitionState(t, state)
	delete(state.Applicable, "dev")
	return state
}

func sameOrdinalState(t *testing.T, state transitionState) transitionState {
	state = cloneTransitionState(t, state)
	a := state.Accepted["dev"]
	a.Roles.Timestamp = transitionIdentity{Version: 6, SHA256: digest('b'), Length: 470}
	state.LastTrusted++
	a.AcceptedAt = state.LastTrusted
	state.Accepted["dev"] = a
	return state
}

func canonicalTransitionBytes(t *testing.T, state transitionState) []byte {
	t.Helper()
	raw, err := json.Marshal(state)
	if err != nil {
		t.Fatal(err)
	}
	value, err := strictjson.Parse(raw, maxRecord, 8)
	if err != nil {
		t.Fatal(err)
	}
	canonical, err := canonicalJSON(value)
	if err != nil {
		t.Fatal(err)
	}
	return canonical
}

func advanceShared(state *acceptedRecord, timestampVersion int64) {
	state.Roles.Timestamp = transitionIdentity{Version: timestampVersion, SHA256: state.Roles.Timestamp.SHA256, Length: state.Roles.Timestamp.Length}
}

func withAcceptedAt(state acceptedRecord, time int64) acceptedRecord {
	state.AcceptedAt = time
	return state
}

func withRoot(state acceptedRecord, root transitionIdentity) acceptedRecord {
	state.Roles.Root = root
	return state
}

func withSharedTimestamp(state acceptedRecord, version int64) acceptedRecord {
	advanceShared(&state, version)
	return state
}

func withTimestampIdentity(state acceptedRecord, identity transitionIdentity) acceptedRecord {
	state.Roles.Timestamp = identity
	return state
}

func advancePromotion(state *transitionState, channel string, channelVersion int64) {
	a := state.Accepted[channel]
	a.Ordinal++
	a.Target = differentTarget(a.Target)
	a.Target.SHA256 = digest('f')
	a.Target.Name = digest('f') + ".motchi-standalone-windows-x64.exe"
	a.Roles.Timestamp = transitionIdentity{Version: 6, SHA256: digest('b'), Length: 470}
	a.Roles.Channel = transitionIdentity{Version: channelVersion, SHA256: digest('e'), Length: 1961}
	a.AcceptedAt = state.LastTrusted + 1
	state.Accepted[channel] = a
	state.LastTrusted++
	app := state.Applicable[channel]
	app.Ordinal = a.Ordinal
	app.Target = a.Target
	app.Channel = a.Roles.Channel
	app.Assignment.Name = channel + "/" + a.Target.Name + ".assignment.json"
	app.Assignment.SHA256 = digest('1')
	app.Assignment.Length = 100
	app.Expires = "2026-12-30T12:30:00Z"
	state.Applicable[channel] = app
}

func differentTarget(target transitionTarget) transitionTarget {
	target.SHA256 = digest('9')
	target.Name = digest('9') + ".motchi-standalone-windows-x64.exe"
	return target
}

func changedIdentity(identity transitionIdentity, version int64) transitionIdentity {
	identity.Version = version
	identity.SHA256 = digest('8')
	return identity
}

func digest(ch byte) string {
	return stringRepeat(ch, 64)
}

func stringRepeat(ch byte, count int) string {
	out := make([]byte, count)
	for i := range out {
		out[i] = ch
	}
	return string(out)
}
