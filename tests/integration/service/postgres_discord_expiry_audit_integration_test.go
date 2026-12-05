package service_test

import (
	"context"
	"net/http"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// durableExpiryClock is a DiscordClock whose original cutoffs can be crossed
// deterministically: either the UTC reading or the monotonic reading moves past
// the 120-second claim lifetime, or the crossing happens on a later sample.
type durableExpiryClock struct {
	mu      sync.Mutex
	base    time.Time
	kind    string
	samples int
	crossAt int
	crossed bool
	inVisit bool
}

// crossedInVisit reports whether the first sample that observed the crossed cutoff
// came from the issuance repository visit.
func (c *durableExpiryClock) crossedInVisit() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.inVisit
}

// issuanceVisitSample reports whether the sample was taken by the issuance
// repository visit closure, which is the caller that runs the liveness check.
func issuanceVisitSample() bool {
	pcs := make([]uintptr, 48)
	frames := runtime.CallersFrames(pcs[:runtime.Callers(2, pcs)])
	for {
		frame, more := frames.Next()
		if strings.Contains(frame.Function, "DiscordV2).issue.func") {
			return true
		}
		if !more {
			return false
		}
	}
}

func (c *durableExpiryClock) now() (time.Time, time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.samples++
	if c.crossAt != 0 && c.samples >= c.crossAt && !c.crossed {
		c.crossed = true
		c.inVisit = issuanceVisitSample()
	}
	utc, mono := c.base, time.Duration(0)
	if c.crossed {
		if c.kind == "utc" {
			utc = c.base.Add(120*time.Second + time.Second)
		} else {
			mono = 120*time.Second + time.Second
		}
	}
	return utc.UTC(), mono
}

// cross moves the original cutoff immediately.
func (c *durableExpiryClock) cross() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.crossed = true
}

// crossAfter crosses the cutoff on the n-th qualified sample taken from now on.
func (c *durableExpiryClock) crossAfter(n int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.crossAt = c.samples + n
}

// rewireDurableExpiry replaces the durable poll flow with one whose clock the test controls.
func rewireDurableExpiry(f *durablePollFixture, clock *durableExpiryClock) {
	f.t.Helper()
	flow, err := svc.NewDiscordV2(f.h.cfg, f.store.V2Repository(), f.h.discord, f.h.transport, clock.now)
	if err != nil {
		f.t.Fatal("create durable DiscordV2 expiry flow")
	}
	f.h.flow = flow
	f.h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x2b)}}
	f.h.handler = f.h.server.Handler()
}

// setMembershipHook runs hook inside the provider membership call, before issuance.
func setMembershipHook(f *durablePollFixture, hook func()) {
	f.h.discord.mu.Lock()
	defer f.h.discord.mu.Unlock()
	f.h.discord.check = func(context.Context, string) error {
		hook()
		return nil
	}
}

// approvedExpiryClaim drives a claim through callback, local confirmation,
// exchange and browser approval, leaving it in the approved phase.
func approvedExpiryClaim(f *durablePollFixture, code string) *testClaim {
	f.t.Helper()
	c := f.availableClaim(code)
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
	f.approveClaim(c)
	f.requirePhase("approval before expiry", c.ID, svc.DiscordApproved)
	return c
}

// requireExpiredIssuance checks the issuance poll: 401, one audited expiry
// cleanup, a terminal claim, and no issuance row or credential state.
func requireExpiredIssuance(f *durablePollFixture, c *testClaim, label string) {
	f.t.Helper()
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusUnauthorized)
	var expired int
	for _, e := range f.g.primaryRows(label, "discord.cleanup") {
		if e.Outcome == "deny" && e.Reason == "expired" {
			expired++
		}
	}
	if expired != 1 {
		f.t.Fatalf("%s committed %d expired cleanup rows, want exactly one", label, expired)
	}
	if n := len(f.g.primaryRows(label, "discord.issue")); n != 0 {
		f.t.Fatalf("%s committed %d issuance rows, want none", label, n)
	}
	f.requirePhase(label, c.ID, svc.DiscordTerminal)
	f.requireNoIssuedState(label)
}

func TestDurableIssuanceCutoffAfterMembershipCommitsAuditedCleanup(t *testing.T) {
	for _, kind := range []string{"utc", "monotonic"} {
		t.Run(kind, func(t *testing.T) {
			f := newDurablePollFixture(t)
			clock := &durableExpiryClock{base: time.Now().UTC(), kind: kind}
			rewireDurableExpiry(f, clock)
			c := approvedExpiryClaim(f, "qa-durable-expiry-after-"+kind)
			setMembershipHook(f, clock.cross)
			requireExpiredIssuance(f, c, "expired right after membership")
		})
	}
}

func TestDurableIssuanceCutoffInsideRepositoryVisitCommitsAuditedCleanup(t *testing.T) {
	for _, kind := range []string{"utc", "monotonic"} {
		t.Run(kind, func(t *testing.T) {
			f := newDurablePollFixture(t)
			clock := &durableExpiryClock{base: time.Now().UTC(), kind: kind}
			rewireDurableExpiry(f, clock)
			c := approvedExpiryClaim(f, "qa-durable-expiry-visit-"+kind)
			// Sample n+1 is the post-membership admission check; sample n+2 is the
			// liveness check at the start of the serialized issuance visit.
			setMembershipHook(f, func() { clock.crossAfter(2) })
			requireExpiredIssuance(f, c, "expired only inside repository visit")
			if !clock.crossedInVisit() {
				t.Fatal("cutoff was first observed outside the issuance visit; the scenario did not exercise the visit")
			}
		})
	}
}
