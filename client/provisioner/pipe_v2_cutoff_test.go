package provisioner

import (
	"testing"
	"time"
)

// slowUTCClock reads its monotonic tick before a UTC read that takes 100 ms.
type slowUTCClock struct {
	mono uint64
	utc  time.Time
	host uint64
}

func (c *slowUTCClock) Sample() (time.Time, uint64, uint64, error) {
	before := c.mono
	c.mono += 100
	return c.utc, before, c.host, nil
}

func TestPipeV2CutoffIsNotJudgedWithAStaleTick(t *testing.T) {
	utc := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	ready := Ready{SignedExpiryUnixMS: uint64(utc.Add(time.Hour).UnixMilli()), MonotonicDeadlineMS: 1050,
		PublicationAnchorMS: 1000, ValidFor: 50 * time.Millisecond}
	clock := &slowUTCClock{mono: 1000, utc: utc, host: 100000}
	if cutoff := offerCutoff(ready, clock.host); cutoff != 1050 {
		t.Fatalf("fixture cutoff = %d", cutoff)
	}
	if validOfferAt(ready, clock, clock.host) {
		t.Fatal("an offer whose cutoff passed during the UTC read was accepted")
	}
	if !validOfferAt(ready, &slowUTCClock{mono: 100, utc: utc, host: 100000}, 100000) {
		t.Fatal("a live offer was refused")
	}
}
