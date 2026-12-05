package provisioner

import (
	"testing"
	"time"
)

// slowUTCClock reads its monotonic tick before a UTC read that takes delay ms.
type slowUTCClock struct {
	mono, delay, host uint64
	utc               time.Time
	samples           int
}

func (c *slowUTCClock) Sample() (time.Time, uint64, uint64, error) {
	c.samples++
	before := c.mono
	c.mono += c.delay
	return c.utc, before, c.host, nil
}

func (c *slowUTCClock) Tick() uint64 { return c.mono }

func TestPipeV2CutoffIsNotJudgedWithAStaleTick(t *testing.T) {
	utc := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	ready := Ready{SignedExpiryUnixMS: uint64(utc.Add(time.Hour).UnixMilli()), MonotonicDeadlineMS: 1050,
		PublicationAnchorMS: 1000, ValidFor: 50 * time.Millisecond}
	clock := &slowUTCClock{mono: 1040, delay: 20, utc: utc, host: 100000}
	if cutoff := offerCutoff(ready, clock.host); cutoff != 1050 {
		t.Fatalf("fixture cutoff = %d", cutoff)
	}
	if validOfferAt(ready, clock, clock.host) {
		t.Fatal("an offer whose cutoff passed during the UTC read was accepted")
	}
	// One trust snapshot only: each can cost up to its own timeout during cancel.
	if clock.samples != 1 {
		t.Fatalf("trust snapshots = %d, want one", clock.samples)
	}
	if !validOfferAt(ready, &slowUTCClock{mono: 1000, delay: 20, utc: utc, host: 100000}, 100000) {
		t.Fatal("a live offer was refused")
	}
}

func TestPipeV2OfferIsNotPublishedPastItsCutoff(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	publish := func(delay uint64) (*slowUTCClock, error) {
		var digest [32]byte
		digest[0] = 1
		var nonce [16]byte
		nonce[0] = 2
		s := &stagedFile{ready: Ready{ProfileID: 1, Channel: Stable, Size: 1, SHA256: digest, Nonce: nonce,
			ValidFor: 50 * time.Millisecond, SignedExpiryUnixMS: uint64(now.Add(time.Minute).UnixMilli())},
			now: func() time.Time { return now }, expires: now.Add(time.Minute)}
		clock := &slowUTCClock{mono: 1000, delay: delay, utc: now, host: 120000}
		_, err := newPendingOffer(&StagedArtifact{state: s, owner: &Coordinator{now: func() time.Time { return now }}},
			7, 2, clock, 120000)
		return clock, err
	}
	if _, err := publish(10); err != nil {
		t.Fatalf("live offer refused: %v", err)
	}
	clock, err := publish(80)
	if err == nil {
		t.Fatal("an offer already past its cutoff was published")
	}
	if clock.samples != 1 {
		t.Fatalf("trust snapshots = %d, want one", clock.samples)
	}
}
