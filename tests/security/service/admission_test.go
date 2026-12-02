package service_test

import (
	"sync"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

type testClock struct {
	mu  sync.Mutex
	now time.Time
}

func (c *testClock) Now() time.Time          { c.mu.Lock(); defer c.mu.Unlock(); return c.now }
func (c *testClock) Advance(d time.Duration) { c.mu.Lock(); defer c.mu.Unlock(); c.now = c.now.Add(d) }

func TestAliasSaturationLeavesSharedCreditsForAnotherIdentity(t *testing.T) {
	clock := &testClock{now: time.Unix(10, 0)}
	a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Minute, PerAlias: 1, PerAccount: 1, PerSource: 100, Shared: 2, MaxBuckets: 32}, clock)
	first, ok := a.Reserve("hot-alias", "acct-hot", "198.51.100.1")
	if !ok {
		t.Fatal("first reservation refused")
	}
	first.Start()
	for n := 0; n < 1000; n++ {
		if _, ok := a.Reserve("hot-alias", "acct-hot", "198.51.100.1"); ok {
			t.Fatalf("over-limit try %d admitted", n)
		}
	}
	other, ok := a.Reserve("other-alias", "acct-other", "198.51.100.2")
	if !ok {
		t.Fatal("rejected traffic consumed shared admission capacity")
	}
	other.Start()
}

func TestConcurrentReservationsAreAtomic(t *testing.T) {
	clock := &testClock{now: time.Unix(15, 0)}
	a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Minute, PerAlias: 1, PerAccount: 1, PerSource: 100, Shared: 5, MaxBuckets: 32}, clock)
	start := make(chan struct{})
	var wg sync.WaitGroup
	var accepted atomic.Int32
	for n := 0; n < 64; n++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			if _, ok := a.Reserve("same", "same", "source"); ok {
				accepted.Add(1)
			}
		}()
	}
	close(start)
	wg.Wait()
	if got := accepted.Load(); got != 1 {
		t.Fatalf("accepted=%d, want exactly one", got)
	}
	if _, ok := a.Reserve("other", "other", "other-source"); !ok {
		t.Fatal("concurrent rejected attempts consumed shared capacity")
	}
}

func TestUnstartedRefundIsExactlyOnceAndWindowExpiryReclaimsBuckets(t *testing.T) {
	clock := &testClock{now: time.Unix(20, 0)}
	a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Second, PerAlias: 1, PerAccount: 1, PerSource: 1, Shared: 1, MaxBuckets: 3}, clock)
	r, ok := a.Reserve("a", "a", "s")
	if !ok {
		t.Fatal("reserve")
	}
	var wg sync.WaitGroup
	var refunds atomic.Int32
	for n := 0; n < 32; n++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			if r.RefundUnstarted() {
				refunds.Add(1)
			}
		}()
	}
	wg.Wait()
	if refunds.Load() != 1 {
		t.Fatalf("refund successes=%d, want 1", refunds.Load())
	}
	next, ok := a.Reserve("b", "b", "s")
	if !ok {
		t.Fatal("unstarted refund did not restore quota")
	}
	next.Start()
	clock.Advance(time.Second)
	if _, ok := a.Reserve("c", "c", "s2"); !ok {
		t.Fatal("expired keys were not reclaimed")
	}
}

func TestLateRefundDoesNotDebitNewAdmissionWindow(t *testing.T) {
	clock := &testClock{now: time.Unix(30, 0)}
	a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Second, PerAlias: 1, PerAccount: 1, PerSource: 1, Shared: 1, MaxBuckets: 3}, clock)
	old, ok := a.Reserve("same", "same", "source")
	if !ok {
		t.Fatal("initial reservation refused")
	}
	clock.Advance(time.Second)
	current, ok := a.Reserve("same", "same", "source")
	if !ok {
		t.Fatal("new window reservation refused")
	}
	if old.RefundUnstarted() || old.Start() {
		t.Fatal("old reservation was not terminally expired")
	}
	if _, ok = a.Reserve("same", "same", "source"); ok {
		t.Fatal("late refund incorrectly restored capacity in the new window")
	}
	current.Start()
}

func TestStaleReservationIsRejectedAtDispatchWithoutChargingNewWindow(t *testing.T) {
	clock := &testClock{now: time.Unix(40, 0)}
	a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Minute, PerAlias: 1, PerAccount: 1, PerSource: 1, Shared: 1, MaxBuckets: 3}, clock)
	old, ok := a.Reserve("acct", "acct", "source")
	if !ok {
		t.Fatal("initial reservation refused")
	}
	clock.Advance(time.Minute)
	if old.Start() {
		t.Fatal("stale reservation dispatched")
	}
	current, ok := a.Reserve("acct", "acct", "source")
	if !ok {
		t.Fatal("stale reservation consumed current-window quota")
	}
	if !current.Start() {
		t.Fatal("current reservation rejected")
	}
}

func TestRefundedReservationCannotStart(t *testing.T) {
	a := svc.NewAdmission(svc.AdmissionConfig{}, &testClock{now: time.Unix(40, 0)})
	r, ok := a.Reserve("alias", "account", "source")
	if !ok || !r.RefundUnstarted() || r.Start() || r.RefundUnstarted() {
		t.Fatal("refund did not permanently settle the reservation")
	}
}

func TestLaterReservationRefundsEveryCurrentBucket(t *testing.T) {
	clock := &testClock{now: time.Unix(50, 0)}
	cfg := svc.AdmissionConfig{PerAlias: 2, PerAccount: 2, PerSource: 2, Shared: 2, MaxBuckets: 3}
	a := svc.NewAdmission(cfg, clock)
	first, ok := a.Reserve("alias", "account", "source")
	if !ok || !first.Start() {
		t.Fatal("initial reservation failed")
	}
	clock.Advance(time.Second)
	later, ok := a.Reserve("alias", "account", "source")
	if !ok || !later.RefundUnstarted() {
		t.Fatal("later same-window reservation did not refund")
	}
	if again, ok := a.Reserve("alias", "account", "source"); !ok || !again.Start() {
		t.Fatal("one or more current buckets retained the refunded charge")
	}
}
