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
		if s.phase == "settled" || s.disconnected {
			return "ignored"
		}
		if !s.fenced {
			return s.fault()
		}
		s.phase, s.child = "settled", false
		if s.now >= min(s.cancelAt+2000, s.host) {
			return "timeout"
		}
		return "cleaned"
	case "cleanup803":
		if !s.fenced || s.phase == "settled" {
			return s.fault()
		}
		s.phase = "settled"
		return "803"
	case "cleanup_tick":
		if s.phase != "cancelling" || s.now < min(s.cancelAt+2000, s.host) {
			return "waiting"
		}
		s.phase = "settled"
		return "timeout"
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
		s.phase, s.fenced, s.cancelAt = "cancelling", true, s.now
		return "fenced"
	case "retry":
		if s.phase != "settled" || s.now >= s.host {
			return "blocked"
		}
		s.fenced, s.child, s.spent = false, false, false
		s.cleanupSent, s.disconnected = false, false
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
