package http_test

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"regexp"
	"slices"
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
		if s.Action == "start" && r.state == "expired" {
			return "503"
		}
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
	Admission []struct {
		Name, Lane string
		Steps      []struct{ Action, ID, Source, Account, Want string }
	}
	Checkpoint, AuditHead string
	Inventory             []struct {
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
	refresh, associated, binding                         string
	grant, unavailable, clockBlocked                     bool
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
		if a.clockBlocked || a.unavailable {
			return 503
		}
		if value != "new" || a.binding == "revoked" || a.binding == "disabled" {
			return 401
		}
		if !a.grant {
			return 403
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
		a.binding = "active"
		access, next := a.issue()
		a.refresh, a.associated = "", ""
		if action == "interactive-on" {
			a.refresh, a.associated, a.familyExpiry = next, access, a.now+a.familyAge
		}
		return 201
	case "refresh":
		if a.clockBlocked || a.unavailable {
			return 503
		}
		if a.binding != "active" || a.refresh == "" || value != a.refresh || a.now >= a.familyExpiry {
			return 401
		}
		if !a.grant {
			delete(a.access, a.associated)
			a.refresh, a.associated = "", ""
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
		if a.clockBlocked {
			return 503
		}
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
	case "restart":
		clear(a.access)
		sample, err := strconv.Atoi(value)
		a.clockBlocked = err != nil || sample < a.now
		if !a.clockBlocked {
			a.now = sample
		}
		return 0
	case "provider":
		a.unavailable = value == "down"
		return 0
	case "reset", "device-revoke", "disable":
		if value != "admin" || action == "reset" && a.binding != "active" {
			return 403
		}
		clear(a.access)
		a.refresh, a.associated = "", ""
		a.binding = map[string]string{"reset": "rebind", "device-revoke": "revoked", "disable": "disabled"}[action]
		return 204
	default:
		return -1
	}
}

type admissionRequest struct{ id, source, account string }

type laneCaps struct{ shared, source, account int }

type admissionLane struct {
	caps           laneCaps
	active, queued []admissionRequest
	sourceRing     []string
	lastServed     string
	lastAccount    map[string]string
}

func (l *admissionLane) enqueue(r admissionRequest) string {
	if len(l.queued) >= l.caps.shared {
		return "503"
	}
	onSource := 0
	for _, q := range l.queued {
		if q.account == r.account && (r.account != "" || q.source == r.source) {
			return "503"
		}
		if q.source == r.source {
			onSource++
		}
	}
	if onSource >= 2 {
		return "503"
	}
	if onSource == 0 {
		tail := len(l.sourceRing)
		if tail > 0 && l.sourceRing[tail-1] == l.lastServed {
			tail--
		}
		l.sourceRing = slices.Insert(l.sourceRing, tail, r.source)
	}
	l.queued = append(l.queued, r)
	return "queued"
}

func (l *admissionLane) dispatch() string {
	if len(l.active) == l.caps.shared {
		return "blocked"
	}
	for cursor, source := range l.sourceRing {
		best := -1
		for n, candidate := range l.queued {
			if candidate.source != source || !l.eligible(candidate) {
				continue
			}
			if best < 0 {
				best = n
				if candidate.account == "" || candidate.account != l.lastAccount[source] {
					break
				}
				continue
			}
			if candidate.account != "" && candidate.account != l.lastAccount[source] {
				best = n
				break
			}
		}
		if best < 0 {
			continue
		}
		r := l.queued[best]
		l.queued = slices.Delete(l.queued, best, best+1)
		l.active = append(l.active, r)
		if r.account != "" {
			l.lastAccount[source] = r.account
		}
		// Advance the cursor past the served source before choosing an account again.
		l.lastServed = source
		l.sourceRing = slices.Concat(l.sourceRing[cursor+1:], l.sourceRing[:cursor])
		if slices.ContainsFunc(l.queued, func(q admissionRequest) bool { return q.source == source }) {
			l.sourceRing = append(l.sourceRing, source)
		}
		return r.id
	}
	return "blocked"
}

func (l *admissionLane) eligible(r admissionRequest) bool {
	source, account := 0, 0
	for _, a := range l.active {
		if a.source == r.source {
			source++
		}
		if a.account == r.account {
			account++
		}
	}
	return source < l.caps.source && (r.account == "" || account < l.caps.account)
}

func TestV2AdmissionGoldens(t *testing.T) {
	limits := obj(t, load(t, "openapi-v2.json")["x-motchi-limits"], "limits")
	lanes := obj(t, limits["concurrency"], "concurrency")
	caps := map[string]laneCaps{
		"auth": {8, 2, 1}, "callback": {4, 1, 1}, "bearer_lookup": {8, 2, 0},
		"protected": {16, 2, 2}, "delivery": {8, 2, 2},
	}
	for name, want := range caps {
		limit := obj(t, lanes[name], name)
		got := laneCaps{integer(limit, "shared"), integer(limit, "trusted_source"), integer(limit, "account")}
		if got != want {
			t.Fatalf("%s caps: got %+v, want %+v", name, got, want)
		}
	}
	if integer(limits, "startup_root_attempts") != 26 {
		t.Fatal("root attempt budget must include the terminal probe")
	}
	for _, f := range policyFixtures(t).Admission {
		t.Run(f.Name, func(t *testing.T) {
			l := admissionLane{caps: caps[f.Lane], lastAccount: map[string]string{}}
			for i, s := range f.Steps {
				got := "unknown"
				switch s.Action {
				case "queue":
					got = l.enqueue(admissionRequest{s.ID, s.Source, s.Account})
				case "dispatch":
					got = l.dispatch()
				case "release":
					for n, a := range l.active {
						if a.id == s.ID {
							l.active = append(l.active[:n], l.active[n+1:]...)
							got = "released"
							break
						}
					}
				}
				if got != s.Want {
					t.Fatalf("step %d %s: got %q, want %q", i+1, s.Action, got, s.Want)
				}
			}
		})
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
	if status, routine := (map[string]int{"routine": 200, "unknown-callback": 303, "pending-poll": 202})[action]; routine {
		return auditResult{status: status}
	}
	denialStatus, denial := map[string]int{
		"deny": 403, "known-proof-failure": 401, "known-proof-replay": 401, "known-callback-replay": 303,
		"callback-denial": 303, "invalidated-bearer": 401, "provider-denial": 403,
	}[action]
	if !primary {
		r := auditResult{status: 503}
		if denial {
			if journal {
				r.spooled = 1
			} else {
				r.closed = true
			}
		}
		return r
	}
	if action == "provider-denial" {
		// The denial follows a winning post-approval poll, which commits its
		// discord.poll/allow/issuing row first (HTTP V2 audit transitions).
		return auditResult{status: denialStatus, events: 2}
	}
	if denial {
		return auditResult{status: denialStatus, events: 1}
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

func auditHex(t *testing.T, s string) [32]byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil || len(b) != 32 {
		t.Fatalf("invalid independent audit digest %q", s)
	}
	return [32]byte(b)
}

func TestV2RestoreGoldens(t *testing.T) {
	fixtures := policyFixtures(t)
	// These digests come from a separate computation in the golden corpus,
	// not from the ledger chosen by the restore candidate.
	expected := auditHex(t, fixtures.Checkpoint)
	expectedHead := auditHex(t, fixtures.AuditHead)
	for _, f := range fixtures.Restore {
		t.Run(f.Name, func(t *testing.T) {
			const first = "11:privileged inspection allowed"
			const denial = "12:proof replay denied"
			checkpoint := eventDigest([32]byte{}, first)
			head := expectedHead
			events := []string{denial}
			switch f.Change {
			case "record":
				events[0] = "12:proof replay allowed"
			case "checkpoint":
				checkpoint[0] ^= 1
			case "forged-chain":
				checkpoint = eventDigest([32]byte{}, "11:privileged inspection denied")
				head = eventDigest(checkpoint, denial)
				if !verifyRestore(f.Days, checkpoint, checkpoint, events, head) {
					t.Fatal("forged candidate must have a self-consistent chain")
				}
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

type inventoryJoin struct {
	environment, channel, ordinal, source string
	name, digest, length                  string
}

type observedInventory struct {
	bytes, object, streamObject                                                  string
	assigned, evidence, supported, spooled, spoolQualified                       bool
	current, bearer, grant                                                       bool
	assignment, target                                                           inventoryJoin
	requestKey, assignmentKey                                                    string
	role, roleVersion, assignmentVersion                                         string
	signedEvidenceHash, evidenceSource, assignmentTag                            string
	evidenceTag                                                                  *inventoryTag
	artifactName, artifactDigest, artifactLength, artifactKind, artifactPlatform string
	targetKind, targetPlatform                                                   string
	streamLimit                                                                  int
}

type inventoryTag struct {
	Name   string `json:"name"`
	Object string `json:"object"`
}

func (i observedInventory) evidenceDigest() string {
	// Hash the exact bytes of the test model's evidence record, including the tag object.
	raw, err := json.Marshal(struct {
		Commit string        `json:"commit"`
		Tag    *inventoryTag `json:"tag"`
	}{i.evidenceSource, i.evidenceTag})
	if err != nil {
		panic(err)
	}
	digest := sha256.Sum256(raw)
	return hex.EncodeToString(digest[:])
}

var evidenceTagObject = regexp.MustCompile(`^[0-9a-f]{40}$`)

func (i observedInventory) matchesEvidenceTag() bool {
	if i.evidenceTag == nil {
		return i.assignmentTag == ""
	}
	return i.assignmentTag != "" && i.assignmentTag == i.evidenceTag.Name && evidenceTagObject.MatchString(i.evidenceTag.Object)
}

func (i observedInventory) signedJoin() bool {
	return i.assigned && i.evidence && i.supported && i.assignment == i.target &&
		i.role == i.assignment.channel && i.roleVersion == i.assignmentVersion &&
		i.requestKey == i.assignmentKey && i.assignmentKey == i.target.digest+"."+i.target.name &&
		i.evidenceDigest() == i.signedEvidenceHash && i.evidenceSource == i.assignment.source &&
		i.matchesEvidenceTag() && i.artifactName == i.target.name &&
		i.artifactDigest == i.target.digest && i.artifactLength == i.target.length &&
		i.artifactKind == i.targetKind && i.artifactPlatform == i.targetPlatform
}

func serveInventory(i observedInventory, exact string) sampleOutcome {
	digest, expected := sha256.Sum256([]byte(i.bytes)), sha256.Sum256([]byte(exact))
	if !i.signedJoin() || !i.spooled && !i.spoolQualified || i.object != "file17" ||
		len(i.bytes) != len(exact) || digest != expected {
		return sampleOutcome{Status: 503}
	}
	// Initially eligible. These are independent observations at response start.
	if !i.bearer {
		return sampleOutcome{Status: 401}
	}
	if !i.grant {
		return sampleOutcome{Status: 403}
	}
	if !i.current {
		return sampleOutcome{Status: 503}
	}
	if i.streamObject != i.object {
		return sampleOutcome{Status: 200, Aborted: true}
	}
	if i.streamLimit < len(exact) {
		return sampleOutcome{200, i.streamLimit, true}
	}
	return sampleOutcome{200, len(exact), false}
}

func TestV2InventoryGoldens(t *testing.T) {
	const exact = "owned-binary"
	digest := sha256.Sum256([]byte(exact))
	target := inventoryJoin{"test", "dev", "12", "reviewed-source", "motchi-standalone-windows-x64.exe", hex.EncodeToString(digest[:]), "12"}
	for _, f := range policyFixtures(t).Inventory {
		t.Run(f.Name, func(t *testing.T) {
			in := observedInventory{bytes: exact, assigned: true, evidence: true, supported: true, spooled: true, current: true,
				bearer: true, grant: true, object: "file17", streamObject: "file17", streamLimit: len(exact),
				assignment: target, target: target, role: "dev", roleVersion: "4", assignmentVersion: "4",
				requestKey: target.digest + "." + target.name, assignmentKey: target.digest + "." + target.name,
				evidenceSource: target.source, assignmentTag: "v0.1.0-dev.1",
				evidenceTag: &inventoryTag{"v0.1.0-dev.1", "0123456789abcdef0123456789abcdef01234567"}, artifactName: target.name,
				artifactDigest: target.digest, artifactLength: target.length, artifactKind: "standalone-runtime-exe",
				artifactPlatform: "windows-x64", targetKind: "standalone-runtime-exe", targetPlatform: "windows-x64"}
			in.signedEvidenceHash = in.evidenceDigest()
			// A path replacement must never select the stream source.
			pathIdentity := in.object
			switch f.Change {
			case "assignment":
				in.assigned = false
			case "evidence":
				in.evidence = false
			case "profile":
				in.supported = false
			case "environment":
				in.assignment.environment = "other"
			case "channel":
				in.assignment.channel = "beta"
			case "ordinal":
				in.assignment.ordinal = "13"
			case "delegated-version":
				in.assignmentVersion = "5"
			case "target-name":
				in.assignmentKey = target.digest + ".other.exe"
			case "request-key":
				in.requestKey = target.digest + ".other.exe"
			case "assignment-digest":
				in.assignment.digest = "other"
			case "assignment-length":
				in.assignment.length = "11"
			case "source":
				in.assignment.source = "other"
			case "evidence-digest":
				in.signedEvidenceHash = strings.Repeat("0", 64)
			case "evidence-source":
				in.evidenceSource = "other"
				in.signedEvidenceHash = in.evidenceDigest()
			case "evidence-tag-name":
				in.evidenceTag.Name = "v0.1.0-dev.2"
				in.signedEvidenceHash = in.evidenceDigest()
			case "evidence-tag-object":
				in.evidenceTag.Object = "fedcba9876543210fedcba9876543210fedcba98"
			case "evidence-tag-malformed-object":
				in.evidenceTag.Object = "refs/tags/v0.1.0-dev.1"
				in.signedEvidenceHash = in.evidenceDigest()
			case "evidence-tag-missing":
				in.evidenceTag = nil
				in.signedEvidenceHash = in.evidenceDigest()
			case "untagged":
				in.assignmentTag, in.evidenceTag = "", nil
				in.signedEvidenceHash = in.evidenceDigest()
			case "evidence-artifact":
				in.artifactDigest = "different-artifact"
			case "evidence-platform":
				in.artifactPlatform = "other-platform"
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
			case "qualified-no-spool", "qualified-grant", "qualified-snapshot", "qualified-bearer":
				in.spooled, in.spoolQualified = false, true
				in.grant, in.current, in.bearer = f.Change != "qualified-grant", f.Change != "qualified-snapshot", f.Change != "qualified-bearer"
			case "stream", "truncate-stream":
				in.streamLimit = 5
			case "stream-swap":
				in.streamObject = "file29" // Full-length, byte-identical substitute.
			case "":
			default:
				t.Fatalf("unknown inventory change %q", f.Change)
			}
			if !in.spooled && !in.spoolQualified {
				in.object = pathIdentity
			}
			if got := serveInventory(in, exact); got != f.sampleOutcome {
				t.Fatalf("got %+v, want %+v", got, f.sampleOutcome)
			}
		})
	}
}
