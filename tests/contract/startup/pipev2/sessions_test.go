package pipev2

import "testing"

type step struct {
	Event, Value, Want, Nonce string
	Generation                uint32
	Now, Number               int
}

type session struct {
	phase, authMode, nonce                          string
	generation                                      uint32
	now, host, ttl, signed, cancelAt, stage         int
	seen                                            map[string]bool
	spent, fenced, child, disconnected, cleanupSent bool
	quarantined, hostBusy, ackReceived              bool
	recovery                                        string
}

func (s *session) apply(e step) string {
	if e.Now != 0 {
		s.now = e.Now
	}
	if e.Generation > s.generation {
		return s.fault()
	}
	if e.Generation != 0 && e.Generation < s.generation {
		return "ignored"
	}
	switch e.Event {
	case "cancelled":
		if s.phase == "settled" || s.disconnected || s.ackReceived {
			return "ignored"
		}
		if s.phase != "cancelling" {
			return s.fault()
		}
		if s.now >= s.cleanupDeadline() {
			return s.cleanupFailed("timeout")
		}
		s.ackReceived = true
		if s.hostBusy {
			return "waiting"
		}
		return s.cleaned()
	case "host_retired":
		s.hostBusy = false
		if s.phase == "cancelling" && s.ackReceived && s.now < s.cleanupDeadline() {
			return s.cleaned()
		}
		return "waiting"
	case "local_cleanup":
		if e.Value != "both_owners_retired" || !s.disconnected {
			return "blocked"
		}
		s.quarantined, s.hostBusy, s.child = false, false, false
		if s.phase == "cancelling" {
			if s.now >= s.cleanupDeadline() {
				s.phase, s.recovery = "settled", "803"
				return "timeout"
			}
			return s.cleaned()
		}
		return "retired"
	case "new_pair":
		if s.phase != "settled" || s.quarantined || !s.disconnected {
			return "blocked"
		}
		s.disconnected = false
		s.generation, s.seen = 0, map[string]bool{}
		return "paired"
	case "recovery_reason":
		return s.recovery
	case "cleanup803":
		if s.phase != "cancelling" {
			if s.phase == "settled" {
				return "ignored"
			}
			return s.fault()
		}
		return s.cleanupFailed("803")
	case "cleanup_tick":
		if s.phase != "cancelling" || s.now < s.cleanupDeadline() {
			return "waiting"
		}
		return s.cleanupFailed("timeout")
	case "provider_cleanup":
		if s.cleanupSent {
			return "ignored"
		}
		if s.phase != "cancelling" || s.disconnected || e.Value != "quiescent_and_retired" {
			return "waiting"
		}
		s.cleanupSent = true
		return "emit_cancelled"
	case "cancel", "session302":
		if s.fenced || s.phase == "settled" {
			return "ignored"
		}
		s.phase, s.fenced, s.cancelAt = "cancelling", true, s.now
		s.hostBusy = s.child || e.Value == "host_busy"
		s.recovery = "901"
		if e.Event == "session302" {
			s.recovery = "302"
		}
		return "fenced"
	case "retry":
		if s.phase != "settled" || s.quarantined || s.disconnected || s.now >= s.host {
			return "blocked"
		}
		s.fenced, s.child, s.spent = false, false, false
		s.cleanupSent, s.ackReceived = false, false
		s.generation++
		s.phase, s.authMode = "authenticating", "browser"
		return "authenticating"
	case "continue", "exit":
		if s.phase != "settled" {
			return "blocked"
		}
		return e.Event
	case "eof":
		s.disconnected = true
		if s.phase == "cancelling" {
			return "waiting"
		}
		s.phase, s.fenced = "settled", true
		return "lost"
	}
	if s.fenced || s.phase == "settled" {
		return "ignored"
	}
	switch e.Event {
	case "auth":
		if s.phase != "signedout" {
			return s.fault()
		}
		s.generation, s.phase, s.authMode = 1, "authenticating", "browser"
		if e.Value == "remembered" {
			s.authMode = "remembered"
		}
		return "authenticating"
	case "grants":
		if s.phase != "authenticating" || s.authMode != e.Value {
			return s.fault()
		}
		s.phase = "select"
		return "select"
	case "select":
		if s.phase != "select" {
			return s.fault()
		}
		s.generation++
		s.phase, s.stage = "provisioning", 3
		return "provisioning"
	case "state":
		if s.phase != "provisioning" || e.Number != s.stage+1 || e.Number > 6 {
			return s.fault()
		}
		s.stage = e.Number
		if s.stage == 6 {
			s.phase = "verified"
		}
		return "stage"
	case "offer":
		nonce := e.Nonce
		if nonce == "" {
			nonce = "first"
		}
		if s.phase != "verified" || s.seen[nonce] || e.Value != "" {
			return s.fault()
		}
		s.seen[nonce] = true
		s.phase, s.nonce = "pending", nonce
		return "pending"
	case "consume":
		if s.phase != "pending" || s.spent || e.Value != "" || e.Nonce != "" && s.nonce != e.Nonce {
			return s.fault()
		}
		if s.expired() {
			return "expired"
		}
		s.phase, s.spent = "consuming", true
		return "spent"
	case "ack":
		if s.phase != "consuming" || !s.spent || e.Value != "" || e.Nonce != "" && s.nonce != e.Nonce {
			return s.fault()
		}
		if s.expired() {
			return "expired"
		}
		s.phase = "starting"
		return "custody"
	case "launch":
		if s.phase != "starting" || s.child {
			return "blocked"
		}
		if s.expired() {
			return "expired"
		}
		if e.Value == "image" {
			s.phase = "settled"
			return "903"
		}
		s.child = true
		return "launched"
	case "ready":
		if s.phase != "starting" || !s.child || e.Value != "" {
			return "ignored"
		}
		if s.now >= s.host {
			s.phase = "settled"
			return "timeout"
		}
		s.phase = "ready"
		return "ready"
	case "outcome":
		switch e.Value {
		case "started":
			if s.phase != "ready" {
				return s.fault()
			}
		case "abandoned", "failed":
			if s.phase != "starting" {
				return s.fault()
			}
		default:
			return s.fault()
		}
		s.phase = "settled"
		return "settled"
	default:
		return "unknown fixture event"
	}
}

func (s *session) cleanupDeadline() int {
	return min(s.cancelAt+2000, s.host)
}

func (s *session) cleanupFailed(outcome string) string {
	s.phase, s.recovery = "settled", "803"
	s.quarantined, s.disconnected = true, true
	return outcome
}

func (s *session) cleaned() string {
	s.phase, s.child = "settled", false
	return "cleaned"
}

func (s *session) expired() bool {
	if s.now < min(s.host, s.ttl, s.signed) {
		return false
	}
	s.phase, s.fenced = "settled", true
	return true
}

func (s *session) fault() string { s.phase, s.fenced = "settled", true; return "fault" }

func TestV2LifecycleGoldens(t *testing.T) {
	var cases []struct {
		Name, Initial     string
		Host, TTL, Signed int
		Steps             []step
	}
	load(t, "fixtures/pipe-v2/sessions.json", &cases)
	for _, tc := range cases {
		t.Run(tc.Name, func(t *testing.T) {
			s := session{phase: "verified", generation: 2, now: 100, host: 120000, ttl: 5100, signed: 5100, stage: 3, seen: map[string]bool{}}
			if tc.Initial != "" {
				s.phase = tc.Initial
			}
			if tc.Initial == "signedout" {
				s.generation = 0
			}
			if tc.Host != 0 {
				s.host = tc.Host
			}
			if tc.TTL != 0 {
				s.ttl = tc.TTL
			}
			if tc.Signed != 0 {
				s.signed = tc.Signed
			}
			for i, e := range tc.Steps {
				if got := s.apply(e); got != e.Want {
					t.Fatalf("step %d %s: got %q, want %q", i+1, e.Event, got, e.Want)
				}
			}
		})
	}
}
