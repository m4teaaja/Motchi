package http_test

import (
	"crypto/sha256"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

type quotaStep struct {
	Action, Want, Route, ID, Account, Device, Source string
	Now, Repeat                                      int
	Unique, UniqueSource                             bool
}

type quotaKey struct {
	dimension int
	id        string
	window    int
}

type reservation struct {
	keys  [4]quotaKey
	state string
}

type quotaLedger struct {
	caps         [4]int
	used         map[quotaKey]int
	reservations map[string]reservation
}

func (l *quotaLedger) apply(s quotaStep, index int) string {
	id := s.ID
	if id == "" {
		id = fmt.Sprint("auto-", index)
	}
	keys := [4]quotaKey{{0, s.Account, s.Now / 60000}, {1, s.Device, s.Now / 60000}, {2, s.Source, s.Now / 60000}, {3, "shared", s.Now / 60000}}
	switch s.Action {
	case "reserve":
		if s.Route != "" && !metered(s.Route) {
			return "404"
		}
		for _, k := range keys {
			if l.used[k] >= l.caps[k.dimension] {
				return "429"
			}
		}
		for _, k := range keys {
			l.used[k]++
		}
		state := "reserved"
		if s.ID == "" {
			state = "started"
		}
		l.reservations[id] = reservation{keys, state}
		return state
	case "start", "refund":
		r, found := l.reservations[id]
		if !found || r.state != "reserved" {
			return "ignored"
		}
		if r.keys[0].window != s.Now/60000 {
			r.state = "expired"
		} else if s.Action == "start" {
			r.state = "started"
		} else {
			for _, k := range r.keys {
				l.used[k]--
			}
			r.state = "refunded"
		}
		l.reservations[id] = r
		return r.state
	case "counts":
		return fmt.Sprintf("%d/%d/%d/%d", l.used[keys[0]], l.used[keys[1]], l.used[keys[2]], l.used[keys[3]])
	default:
		return "unknown fixture action"
	}
}

var meteredRelease = regexp.MustCompile(`^/v1/releases/(metadata/(timestamp\.json|[1-9][0-9]{0,9}\.(root|snapshot|targets|stable|beta|dev)\.json)|targets/[0-9a-f]{64}\.[a-z0-9][a-z0-9.-]{0,95})$`)

func metered(route string) bool { return route == "/v2/me" || meteredRelease.MatchString(route) }

type sampleOutcome struct {
	Status, Bytes int
	Aborted       bool
}

type policyFixturesV2 struct {
	Quota []struct {
		Name  string
		Steps []quotaStep
	}
	Auth []struct {
		Name  string
		Steps [][]any
	}
	Audit []struct {
		Name, Action                       string
		Primary, Journal, Closed           bool
		Status, Mutations, Events, Spooled int
	}
	Restore []struct {
		Name, Change string
		Days         int
		Accepted     bool
	}
	Inventory []struct {
		Name, Change string
		sampleOutcome
	}
}

func policyFixtures(t *testing.T) policyFixturesV2 {
	t.Helper()
	var fixtures policyFixturesV2
	v2Fixtures(t, "policy", &fixtures)
	return fixtures
}

func TestV2QuotaGoldens(t *testing.T) {
	limits := obj(t, load(t, "openapi-v2.json")["x-motchi-limits"], "limits")
	raw := obj(t, limits["delivery_per_60s"], "delivery quota")
	caps := [4]int{integer(raw, "account"), integer(raw, "device"), integer(raw, "trusted_source"), integer(raw, "shared")}
	if caps != [4]int{32, 32, 96, 512} {
		t.Fatalf("wrong quotas %v", caps)
	}
	for _, f := range policyFixtures(t).Quota {
		t.Run(f.Name, func(t *testing.T) {
			l := quotaLedger{caps, map[quotaKey]int{}, map[string]reservation{}}
			index := 0
			for _, s := range f.Steps {
				n := max(s.Repeat, 1)
				for i := 0; i < n; i++ {
					input := s
					if input.Account == "" {
						input.Account = "a1"
					}
					if input.Device == "" {
						input.Device = "d1"
					}
					if input.Source == "" {
						input.Source = "s1"
					}
					if input.Unique {
						input.Account = fmt.Sprint("a-", index)
						input.Device = fmt.Sprint("d-", index)
					}
					if input.UniqueSource {
						input.Source = fmt.Sprint("s-", index)
					}
					if got := l.apply(input, index); got != s.Want {
						t.Fatalf("step %d %s: got %q, want %q", index, s.Action, got, s.Want)
					}
					index++
				}
			}
		})
	}
}

type authLedger struct {
	now, issued, familyExpiry, accessAge, cap, familyAge int
	access                                               map[string]int
	refresh, associated                                  string
	grant                                                bool
}

func (a *authLedger) issue() (string, string) {
	a.issued++
	access, refresh := fmt.Sprintf("a%d", a.issued), fmt.Sprintf("r%d", a.issued)
	a.access[access] = a.now + a.accessAge
	return access, refresh
}

func (a *authLedger) apply(action, value string) int {
	switch action {
	case "interactive-on", "interactive-off":
		if value != "new" {
			return 401
		}
		live := 0
		for _, expiry := range a.access {
			if a.now < expiry {
				live++
			}
		}
		if live >= a.cap {
			return 503
		}
		access, next := a.issue()
		a.refresh, a.associated = "", ""
		if action == "interactive-on" {
			a.refresh, a.associated, a.familyExpiry = next, access, a.now+a.familyAge
		}
		return 201
	case "refresh":
		if a.refresh == "" || value != a.refresh || a.now >= a.familyExpiry {
			return 401
		}
		if !a.grant {
			return 403
		}
		live := 0
		for token, expiry := range a.access {
			if token != a.associated && a.now < expiry {
				live++
			}
		}
		if live >= a.cap {
			return 503
		}
		delete(a.access, a.associated)
		a.associated, a.refresh = a.issue()
		return 200
	case "me", "revoke":
		if a.now >= a.access[value] {
			return 401
		}
		if action == "revoke" {
			delete(a.access, value)
			return 204
		}
		if !a.grant {
			return 403
		}
		return 200
	case "set-time":
		n, err := strconv.Atoi(value)
		if err != nil || n < a.now {
			return -1
		}
		a.now = n
		return 0
	case "grant":
		a.grant = value == "on"
		return 0
	case "reset":
		if value != "admin" {
			return 403
		}
		clear(a.access)
		a.refresh, a.associated = "", ""
		return 204
	default:
		return -1
	}
}

func TestV2AuthPolicyGoldens(t *testing.T) {
	limits := obj(t, load(t, "openapi-v2.json")["x-motchi-limits"], "limits")
	for name, want := range map[string]int{"challenge_seconds": 120, "access_seconds": 300, "access_sessions": 3, "refresh_family_seconds": 2592000} {
		if got := integer(limits, name); got != want {
			t.Fatalf("%s = %d, want %d", name, got, want)
		}
	}
	for _, f := range policyFixtures(t).Auth {
		t.Run(f.Name, func(t *testing.T) {
			a := authLedger{access: map[string]int{}, grant: true, accessAge: 300, cap: 3, familyAge: 2592000}
			for i, s := range f.Steps {
				if got := a.apply(s[0].(string), s[1].(string)); got != int(s[2].(float64)) {
					t.Fatalf("step %d %s: got %d, want %v", i+1, s[0], got, s[2])
				}
			}
		})
	}
}

type auditResult struct {
	status, mutations, events, spooled int
	closed                             bool
}

func auditAction(action string, primary, journal bool) auditResult {
	if action == "routine" {
		return auditResult{status: 200}
	}
	if !primary {
		r := auditResult{status: 503}
		if action == "deny" {
			if journal {
				r.spooled = 1
			} else {
				r.closed = true
			}
		}
		return r
	}
	if action == "deny" {
		return auditResult{status: 403, events: 1}
	}
	return auditResult{status: 204, events: 1, mutations: 1}
}

func TestV2AuditGoldens(t *testing.T) {
	for _, f := range policyFixtures(t).Audit {
		t.Run(f.Name, func(t *testing.T) {
			want := auditResult{f.Status, f.Mutations, f.Events, f.Spooled, f.Closed}
			if got := auditAction(f.Action, f.Primary, f.Journal); got != want {
				t.Fatalf("got %+v, want %+v", got, want)
			}
		})
	}
}

func eventDigest(prev [32]byte, event string) [32]byte {
	return sha256.Sum256(append(prev[:], []byte(event)...))
}

func verifyRestore(days int, checkpoint, expectedCheckpoint [32]byte, events []string, head [32]byte) bool {
	if days < 90 || checkpoint != expectedCheckpoint {
		return false
	}
	seen := map[string]string{}
	h := checkpoint
	for _, event := range events {
		id, _, ok := strings.Cut(event, ":")
		if !ok {
			return false
		}
		if existing, ok := seen[id]; ok {
			if existing != event {
				return false
			}
			continue
		}
		seen[id] = event
		h = eventDigest(h, event)
	}
	return h == head
}

func TestV2RestoreGoldens(t *testing.T) {
	for _, f := range policyFixtures(t).Restore {
		t.Run(f.Name, func(t *testing.T) {
			first := "11:privileged inspection allowed"
			denial := "12:proof replay denied"
			checkpoint := eventDigest([32]byte{}, first)
			expected := checkpoint
			head := eventDigest(checkpoint, denial)
			events := []string{denial}
			switch f.Change {
			case "record":
				events[0] = "12:proof replay allowed"
			case "checkpoint":
				checkpoint[0] ^= 1
			case "missing":
				checkpoint = [32]byte{}
			case "duplicate":
				events = append(events, denial)
			case "conflicting-duplicate":
				events = append(events, "12:proof replay allowed")
			case "":
			default:
				t.Fatalf("unknown restore change %q", f.Change)
			}
			if got := verifyRestore(f.Days, checkpoint, expected, events, head); got != f.Accepted {
				t.Fatalf("got %v, want %v", got, f.Accepted)
			}
		})
	}
}

type observedInventory struct {
	bytes                                                          string
	assigned, evidence, supported, spooled, current, bearer, grant bool
	object, pinned                                                 string
	streamLimit                                                    int
}

func serveInventory(i observedInventory, exact string) sampleOutcome {
	if !i.bearer {
		return sampleOutcome{Status: 401}
	}
	if !i.grant {
		return sampleOutcome{Status: 403}
	}
	digest, expected := sha256.Sum256([]byte(i.bytes)), sha256.Sum256([]byte(exact))
	if !i.assigned || !i.evidence || !i.supported || !i.spooled || !i.current || i.object != i.pinned ||
		len(i.bytes) != len(exact) || digest != expected {
		return sampleOutcome{Status: 503}
	}
	if i.streamLimit < len(exact) {
		return sampleOutcome{200, i.streamLimit, true}
	}
	return sampleOutcome{200, len(exact), false}
}

func TestV2InventoryGoldens(t *testing.T) {
	const exact = "owned-binary"
	for _, f := range policyFixtures(t).Inventory {
		t.Run(f.Name, func(t *testing.T) {
			in := observedInventory{bytes: exact, assigned: true, evidence: true, supported: true, spooled: true, current: true,
				bearer: true, grant: true, object: "file17", pinned: "file17", streamLimit: len(exact)}
			// The observed path can be replaced independently of the previously pinned object.
			pathIdentity := "file17"
			switch f.Change {
			case "assignment":
				in.assigned = false
			case "evidence":
				in.evidence = false
			case "profile":
				in.supported = false
			case "spool-missing":
				in.spooled = false
			case "digest":
				in.bytes = "fake--binary"
			case "length":
				in.bytes = in.bytes[:5]
			case "identity":
				in.object = "file29"
			case "mutated":
				in.bytes = "X" + exact[1:]
			case "replace-path":
				pathIdentity = "file29"
			case "snapshot":
				in.current = false
			case "grant":
				in.grant = false
			case "bearer":
				in.bearer = false
			case "stream", "truncate-stream", "stream-swap":
				in.streamLimit = 5
			case "":
			default:
				t.Fatalf("unknown inventory change %q", f.Change)
			}
			if !in.spooled {
				in.object = pathIdentity
			}
			if got := serveInventory(in, exact); got != f.sampleOutcome {
				t.Fatalf("got %+v, want %+v", got, f.sampleOutcome)
			}
		})
	}
}
