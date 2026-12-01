package provisioner

import (
	"context"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"math"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type v2Vector struct {
	Name, Direction, Payload, Wire, Error string
	Type                                  uint16
	Sequence, Generation                  uint32
}

func TestPipeV2ProviderGoldenReplay(t *testing.T) {
	b, err := os.ReadFile(filepath.Join("..", "..", "contracts", "startup", "fixtures", "pipe-v2", "frames.json"))
	if err != nil {
		t.Fatal(err)
	}
	var vectors []v2Vector
	if err = json.Unmarshal(b, &vectors); err != nil {
		t.Fatal(err)
	}
	checked := 0
	for _, v := range vectors {
		if v.Direction != "P" || v.Error != "" {
			continue
		}
		payload, err := hex.DecodeString(v.Payload)
		if err != nil {
			t.Fatal(err)
		}
		raw, err := encodePipeV2Frame(pipeV2Frame{kind: v.Type, seq: v.Sequence, generation: v.Generation, payload: payload})
		if err != nil {
			t.Fatalf("%s: %v", v.Name, err)
		}
		if hex.EncodeToString(raw) != v.Wire {
			t.Fatalf("%s: provider bytes differ", v.Name)
		}
		checked++
	}
	if checked < 10 {
		t.Fatalf("replayed only %d provider golden frames", checked)
	}
}

type countingReader struct {
	b []byte
	n int
}

func (r *countingReader) Read(p []byte) (int, error) {
	if r.n == len(r.b) {
		return 0, errors.New("unexpected payload read")
	}
	n := copy(p, r.b[r.n:])
	r.n += n
	return n, nil
}
func TestPipeV2MixedMajorRejectedBeforePayload(t *testing.T) {
	frame := make([]byte, pipeV2Header)
	copy(frame, "MTSP")
	frame[4] = 1
	binary.LittleEndian.PutUint16(frame[6:], p2ConsumeReady)
	binaryPut32(frame[12:], 1)
	binaryPut32(frame[16:], 1)
	binaryPut32(frame[20:], 16)
	r := &countingReader{b: append(frame, make([]byte, 16)...)}
	_, err := readPipeV2Frame(r, true)
	var f pipeFault
	if !errors.As(err, &f) || f != "unsupported_major" || r.n != pipeV2Header {
		t.Fatalf("major fault=%v bytes read=%d", err, r.n)
	}
}
func binaryPut32(p []byte, v uint32) {
	p[0] = byte(v)
	p[1] = byte(v >> 8)
	p[2] = byte(v >> 16)
	p[3] = byte(v >> 24)
}

type fixedV2Clock struct {
	utc        time.Time
	mono, host uint64
	err        error
}

func (c *fixedV2Clock) Sample() (time.Time, uint64, uint64, error) {
	return c.utc, c.mono, c.host, c.err
}

type okCustody struct {
	calls int
	err   error
}

func (c *okCustody) Confirm(context.Context, *StagedArtifact, Ready) error { c.calls++; return c.err }

func TestPipeV2ExpiryEqualityAndOverflow(t *testing.T) {
	expiry := time.Unix(100, 0).UTC()
	if _, err := bindPipeV2Expiry(expiry, expiry, 10, 1000); err == nil {
		t.Fatal("expiry equality accepted")
	}
	if _, err := bindPipeV2Expiry(expiry.Add(time.Second), expiry, math.MaxUint64-1, math.MaxUint64); err == nil {
		t.Fatal("monotonic overflow accepted")
	}
	r, err := bindPipeV2Expiry(expiry.Add(1500*time.Microsecond), expiry, 10, 1000)
	if err != nil {
		t.Fatal(err)
	}
	if r.MonotonicDeadlineMS != 11 || r.PublicationAnchorMS != 10 {
		t.Fatalf("non-conservative expiry conversion: %+v", r)
	}
	ready := Ready{SignedExpiryUnixMS: uint64(expiry.Add(time.Second).UnixMilli()), MonotonicDeadlineMS: 100, PublicationAnchorMS: 10, ValidFor: 90 * time.Millisecond}
	clock := &fixedV2Clock{utc: expiry, mono: 100, host: 1000}
	if validOfferAt(ready, clock, 1000) {
		t.Fatal("offer remained valid at monotonic deadline equality")
	}
}

func TestPipeV2LostAckAndReplayedNonceFailClosed(t *testing.T) {
	now := time.Now()
	owner := &Coordinator{now: func() time.Time { return now }}
	var digest [32]byte
	digest[0] = 1
	var nonce [16]byte
	nonce[0] = 2
	s := &stagedFile{ready: Ready{ProfileID: 1, Channel: Stable, Size: 1, SHA256: digest, Nonce: nonce, ValidFor: time.Minute, SignedExpiryUnixMS: uint64(now.Add(time.Minute).UnixMilli())}, now: func() time.Time { return now }, expires: now.Add(time.Minute)}
	a := &StagedArtifact{state: s, owner: owner}
	clock := &fixedV2Clock{utc: now, mono: 500, host: 120000}
	offer, err := newPendingOffer(a, 7, 2, clock, 120000)
	if err != nil {
		t.Fatal(err)
	}
	custody := &okCustody{}
	ack, ackDeadline, err := offer.consume(context.Background(), 7, 2, nonce[:], clock, custody, 3)
	if err != nil {
		t.Fatal(err)
	}
	if ack.kind != p2ReadyConsumed || custody.calls != 1 {
		t.Fatal("offer did not yield one custody ACK")
	}
	if ackDeadline.IsZero() || !time.Now().Before(ackDeadline) {
		t.Fatal("consume did not yield a future ACK write deadline")
	}
	// Simulate a lost ACK: provider must not replay it or permit a second claim.
	if _, _, err = offer.consume(context.Background(), 7, 2, nonce[:], clock, custody, 4); err == nil {
		t.Fatal("replayed nonce produced another ACK")
	}
	if custody.calls != 1 {
		t.Fatal("custody callback repeated")
	}
}

func TestPipeV2Protected302KeepsCancelAdmissionOpen(t *testing.T) {
	// A protected 302 must keep CANCEL admission open: the live provider actor
	// reports 302 and still acknowledges a matching CANCEL after owned cleanup,
	// rather than dropping the generation so the CANCEL is ignored.
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{}, verifier: pipeTestVerifier{expiry: now.Add(time.Minute)},
		host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1},
		root: t.TempDir(), now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return nil, nil, failure(StageAuthenticate, CodeSessionExpired, nil)
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, &pipeTestCustody{}, nil)
	}()
	if err := writeController(client, p2Hello, 0, 1, []byte{0, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2DeviceAuth, 1, 2, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	frame, err := readProvider(client)
	if err != nil {
		t.Fatal(err)
	}
	if binary.LittleEndian.Uint16(frame[6:8]) != p2Error || binary.LittleEndian.Uint16(frame[24:26]) != uint16(CodeSessionExpired) {
		t.Fatalf("expected protected 302, got %x", frame)
	}
	// A matching CANCEL must still be admitted and acknowledged exactly once.
	if err := writeController(client, p2Cancel, 1, 3, nil); err != nil {
		t.Fatal(err)
	}
	frame, err = readProvider(client)
	if err != nil {
		t.Fatal(err)
	}
	if binary.LittleEndian.Uint16(frame[6:8]) != p2Cancelled {
		t.Fatalf("expected CANCELLED after 302, got %x", frame)
	}
	// A duplicate CANCEL for the already-cancelled generation must be dropped
	// without a second CANCELLED acknowledgement.
	if err := writeController(client, p2Cancel, 1, 4, nil); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Shutdown, 0, 5, nil); err != nil {
		t.Fatal(err)
	}
	if _, err := readProvider(client); err == nil {
		t.Fatal("duplicate CANCEL produced a second acknowledgement")
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

type v2RevalidateTarget struct {
	expires time.Time
	err     error
}

func (v v2RevalidateTarget) TargetIdentity() policy.TargetIdentity        { return policy.TargetIdentity{} }
func (v v2RevalidateTarget) TargetChannel() Channel                       { return Stable }
func (v v2RevalidateTarget) VerifyPayload([]byte) error                   { return nil }
func (v v2RevalidateTarget) ExpiresAt() time.Time                         { return v.expires }
func (v v2RevalidateTarget) ApplicabilityExpiresAt() time.Time            { return v.expires }
func (v v2RevalidateTarget) ApplicabilityIdentity() policy.TargetIdentity { return v.TargetIdentity() }
func (v v2RevalidateTarget) ApplicabilityChannel() Channel                { return v.TargetChannel() }
func (v v2RevalidateTarget) Commit(context.Context) (time.Time, error)    { return time.Now(), nil }
func (v v2RevalidateTarget) Revalidate(context.Context, time.Time) error  { return v.err }

func TestReleaseClockAndRootAreRecheckedAtPublicationAndClaim(t *testing.T) {
	now := time.Now().UTC()
	op := &operation{generation: 2}
	c := &Coordinator{now: func() time.Time { return now }}
	staged := &stagedFile{}
	_, err := c.commitReady(context.Background(), op, staged, 1, [32]byte{1}, Stable, v2RevalidateTarget{expires: now.Add(time.Minute), err: policy.ErrClock}, now, true, nil)
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeMetadataInvalid {
		t.Fatalf("clock regression published offer: %v", err)
	}
	owner := &Coordinator{now: func() time.Time { return now }}
	s := &stagedFile{ready: Ready{ProfileID: 1, Channel: Stable, Size: 1, SHA256: [32]byte{1}, Nonce: [16]byte{1}, ValidFor: time.Minute}, now: func() time.Time { return now }, expires: now.Add(time.Minute), revalidate: func(context.Context, time.Time) error { return policy.ErrRollback }}
	if _, err := (&StagedArtifact{state: s, owner: owner}).Claim(context.Background()); !errors.As(err, &f) || f.Code != CodeStartFailed {
		t.Fatalf("root rotation at claim was accepted: %v", err)
	}
	s.revalidate = nil
	s.now = func() time.Time { return s.expires }
	if _, err := (&StagedArtifact{state: s, owner: owner}).Claim(context.Background()); !errors.As(err, &f) || f.Code != CodeStartFailed {
		t.Fatalf("expiry equality at claim was accepted: %v", err)
	}
}

func TestV2ResultModeMapsRequestToResult(t *testing.T) {
	if v2ResultMode(1) != 2 || v2ResultMode(2) != 1 || v2ResultMode(0) != 0 {
		t.Fatal("result mode must reverse the request mode and reject unknown modes")
	}
}

type delayingCustody struct {
	clock *fixedV2Clock
	delay time.Duration
}

func (c *delayingCustody) Confirm(context.Context, *StagedArtifact, Ready) error {
	c.clock.mono += uint64(c.delay / time.Millisecond)
	c.clock.utc = c.clock.utc.Add(c.delay)
	return nil
}

func TestPipeV2DelayedCustodyDoesNotAckAfterExpiry(t *testing.T) {
	now := time.Now().UTC()
	owner := &Coordinator{now: func() time.Time { return now }}
	var digest [32]byte
	digest[0] = 1
	var nonce [16]byte
	nonce[0] = 2
	s := &stagedFile{ready: Ready{ProfileID: 1, Channel: Stable, Size: 1, SHA256: digest, Nonce: nonce,
		ValidFor: time.Second, SignedExpiryUnixMS: uint64(now.Add(10 * time.Second).UnixMilli())},
		now: func() time.Time { return now }, expires: now.Add(10 * time.Second)}
	a := &StagedArtifact{state: s, owner: owner}
	clock := &fixedV2Clock{utc: now, mono: 1000, host: 120000}
	offer, err := newPendingOffer(a, 7, 2, clock, 120000)
	if err != nil {
		t.Fatal(err)
	}
	// The custody callback advances the clock past the offer's TTL window. The
	// provider must not emit READY_CONSUMED after that recheck.
	custody := &delayingCustody{clock: clock, delay: 2 * time.Second}
	ack, _, err := offer.consume(context.Background(), 7, 2, nonce[:], clock, custody, 3)
	if err == nil || ack.kind != 0 {
		t.Fatalf("delayed custody yielded an ACK after expiry: %v", err)
	}
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeMetadataExpired {
		t.Fatalf("expected metadata expiry after custody, got %v", err)
	}
}

type applicabilityTarget struct {
	expires, applicable time.Time
}

type wrongApplicabilityBinding struct{ applicabilityTarget }

func (v wrongApplicabilityBinding) ApplicabilityIdentity() policy.TargetIdentity {
	return policy.TargetIdentity{Name: "other-target"}
}

func (v applicabilityTarget) TargetIdentity() policy.TargetIdentity        { return policy.TargetIdentity{} }
func (v applicabilityTarget) TargetChannel() Channel                       { return Stable }
func (v applicabilityTarget) VerifyPayload([]byte) error                   { return nil }
func (v applicabilityTarget) ExpiresAt() time.Time                         { return v.expires }
func (v applicabilityTarget) ApplicabilityExpiresAt() time.Time            { return v.applicable }
func (v applicabilityTarget) ApplicabilityIdentity() policy.TargetIdentity { return v.TargetIdentity() }
func (v applicabilityTarget) ApplicabilityChannel() Channel                { return v.TargetChannel() }
func (v applicabilityTarget) Commit(context.Context) (time.Time, error)    { return v.expires, nil }
func (v applicabilityTarget) Revalidate(context.Context, time.Time) error  { return nil }

func TestCommitReadyCarriesEarliestApplicabilityExpiry(t *testing.T) {
	now := time.Now().UTC()
	op := &operation{generation: 2}
	c := &Coordinator{now: func() time.Time { return now }, active: op}
	staged := &stagedFile{}
	tuf := now.Add(time.Hour)
	app := now.Add(2 * time.Second)
	artifact, err := c.commitReady(context.Background(), op, staged, 1, [32]byte{1}, Stable,
		applicabilityTarget{expires: tuf, applicable: app}, now, true, nil)
	if err != nil {
		t.Fatal(err)
	}
	if got := artifact.Handoff().SignedExpiryUnixMS; got != uint64(app.UnixMilli()) {
		t.Fatalf("offer carried TUF expiry %d instead of earliest applicability %d", got, app.UnixMilli())
	}
	if got := artifact.Handoff().ValidFor; got > 2*time.Second {
		t.Fatalf("offer TTL %v exceeds the earliest applicability expiry", got)
	}
}

func TestProductionVerifierDoesNotFakeApplicability(t *testing.T) {
	// The production S05 verifier must not claim an applicability expiry it
	// cannot authenticate: the TUF role-chain expiry is not release
	// applicability, and returning it as ApplicabilityExpiresAt would let an
	// earlier signed applicability lapse while an offer stays valid.
	if _, ok := any(releaseTarget{}).(ApplicabilityTarget); ok {
		t.Fatal("production verifier claims unauthenticated applicability")
	}
}

type noApplicabilityTarget struct{ expires time.Time }

func (v noApplicabilityTarget) TargetIdentity() policy.TargetIdentity     { return policy.TargetIdentity{} }
func (v noApplicabilityTarget) TargetChannel() Channel                    { return Stable }
func (v noApplicabilityTarget) VerifyPayload([]byte) error                { return nil }
func (v noApplicabilityTarget) ExpiresAt() time.Time                      { return v.expires }
func (v noApplicabilityTarget) Commit(context.Context) (time.Time, error) { return v.expires, nil }

func TestCommitReadyRejectsMissingApplicability(t *testing.T) {
	now := time.Now().UTC()
	op := &operation{generation: 2}
	c := &Coordinator{now: func() time.Time { return now }, active: op}
	staged := &stagedFile{}
	// A verifier result with no authenticated applicability must produce zero
	// offers, and a zero applicability expiry is likewise missing evidence.
	if _, err := c.commitReady(context.Background(), op, staged, 1, [32]byte{1}, Stable,
		noApplicabilityTarget{expires: now.Add(time.Hour)}, now, true, nil); err == nil {
		t.Fatal("publication without authenticated applicability produced an offer")
	}
	if _, err := c.commitReady(context.Background(), op, staged, 1, [32]byte{1}, Stable,
		applicabilityTarget{expires: now.Add(time.Hour), applicable: time.Time{}}, now, true, nil); err == nil {
		t.Fatal("zero applicability expiry produced an offer")
	}
	if _, err := c.commitReady(context.Background(), op, staged, 1, [32]byte{1}, Stable,
		wrongApplicabilityBinding{applicabilityTarget{expires: now.Add(time.Hour), applicable: now.Add(time.Minute)}}, now, true, nil); err == nil {
		t.Fatal("applicability for a different target produced an offer")
	}
}

func TestCommitReadyV1CompatibilityDoesNotRequireApplicability(t *testing.T) {
	now := time.Now().UTC()
	op := &operation{generation: 2}
	c := &Coordinator{now: func() time.Time { return now }, active: op}
	events := NewEvents()
	artifact, err := c.commitReady(context.Background(), op, &stagedFile{}, 1, [32]byte{1}, Stable,
		noApplicabilityTarget{expires: now.Add(time.Hour)}, now, false, events)
	if err != nil || artifact == nil {
		t.Fatalf("V1 publication without V2 applicability was rejected: artifact=%v err=%v", artifact, err)
	}
	select {
	case event := <-events.Receive():
		if event.Kind != EventReady || event.Ready == nil {
			t.Fatalf("V1 compatibility path did not publish Ready: %+v", event)
		}
	default:
		t.Fatal("V1 compatibility path did not publish Ready")
	}
}

func TestPipeV2FrameBudgetFaultsOnOverflow(t *testing.T) {
	var frames uint32 = pipeV2MaxFramesPerGeneration
	// At the combined budget, a further ingress or egress frame faults.
	if err := chargeFrame(&frames, 2, 2); err == nil {
		t.Fatal("frame at the generation budget was accepted")
	}
	// Generation-0 control frames and frames for another generation are not billed.
	if err := chargeFrame(&frames, 2, 0); err != nil {
		t.Fatalf("generation-0 frame billed against the budget: %v", err)
	}
	if err := chargeFrame(&frames, 2, 3); err != nil {
		t.Fatalf("frame for another generation billed against the budget: %v", err)
	}
	// Below the budget, frames are accepted and advance the counter.
	var under uint32 = pipeV2MaxFramesPerGeneration - 1
	if err := chargeFrame(&under, 2, 2); err != nil {
		t.Fatalf("frame under the budget faulted: %v", err)
	}
	if under != pipeV2MaxFramesPerGeneration {
		t.Fatalf("counter did not advance to the budget: %d", under)
	}
}

func TestPipeOwnedStageCannotBeReleasedThroughArtifact(t *testing.T) {
	path := filepath.Join(t.TempDir(), "owned-stage")
	if err := os.WriteFile(path, []byte("fixture"), 0600); err != nil {
		t.Fatal(err)
	}
	s := &stagedFile{path: path, unpinDir: func() {}, unpinRoot: func() {}}
	c := &Coordinator{}
	if err := c.bindPipe(&pipeRun{stop: func() {}, done: make(chan struct{})}); err != nil {
		t.Fatal(err)
	}
	c.staged, c.lease = s, func() error { t.Fatal("Pipe-owned lease released"); return nil }
	a := &StagedArtifact{state: s, owner: c}
	if err := a.Close(); err == nil {
		t.Fatal("Pipe-owned stage was treated as settled")
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatalf("Pipe custody was destroyed: %v", err)
	}
}

func TestBoundedWriterCoalescesProgressForLargeTransfers(t *testing.T) {
	events := NewEvents()
	// Retain every attempted progress frame so the assertion measures the
	// writer's generation budget rather than mailbox backpressure.
	events.queue = make(chan Event, 4096)
	stop := make(chan struct{})
	reached := make(chan struct{})
	count := make(chan int, 1)
	go func() {
		n := 0
		for {
			select {
			case e := <-events.Receive():
				if e.Kind == EventProgress {
					n++
					if e.Done == MaxArtifactBytes {
						close(reached)
					}
				}
			case <-stop:
				count <- n
				return
			}
		}
	}()
	const total = MaxArtifactBytes
	w := &boundedWriter{w: io.Discard, limit: total, events: events, generation: 1, ctx: context.Background()}
	chunk := make([]byte, total/2048)
	for i := 0; i < 2048; i++ {
		if n, err := w.Write(chunk); err != nil || n != len(chunk) {
			t.Fatalf("write %d: %d %v", i, n, err)
		}
	}
	<-reached
	close(stop)
	if got := <-count; got > 128 {
		t.Fatalf("large transfer emitted %d progress frames, want at most 128", got)
	}
}

func TestPipeV2BlockedAckCannotCompleteAtCutoff(t *testing.T) {
	now := time.Now()
	owner := &Coordinator{now: func() time.Time { return now }}
	var digest [32]byte
	digest[0] = 1
	var nonce [16]byte
	nonce[0] = 2
	// A short offer so the consume yields a near-future write deadline.
	s := &stagedFile{ready: Ready{ProfileID: 1, Channel: Stable, Size: 1, SHA256: digest, Nonce: nonce,
		ValidFor: 100 * time.Millisecond, SignedExpiryUnixMS: uint64(now.Add(100 * time.Millisecond).UnixMilli())},
		now: func() time.Time { return now }, expires: now.Add(100 * time.Millisecond)}
	a := &StagedArtifact{state: s, owner: owner}
	clock := &fixedV2Clock{utc: now, mono: 1000, host: 120000}
	offer, err := newPendingOffer(a, 7, 2, clock, 120000)
	if err != nil {
		t.Fatal(err)
	}
	ack, deadline, err := offer.consume(context.Background(), 7, 2, nonce[:], clock, &okCustody{}, 1)
	if err != nil {
		t.Fatal(err)
	}
	if ack.kind != p2ReadyConsumed || deadline.IsZero() {
		t.Fatal("consume did not yield a READY_CONSUMED ACK with a deadline")
	}
	// Wire-level evidence: write the ACK over a blocked connection with no peer
	// reader. The write must fail at the cutoff rather than complete after it.
	server, client := net.Pipe()
	defer client.Close()
	w := v2Writer{conn: server}
	start := time.Now()
	err = w.sendBy(ack.kind, ack.generation, ack.payload, deadline)
	if err == nil {
		t.Fatal("blocked ACK completed after the cutoff")
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("blocked ACK write was not bounded by the deadline: %v", elapsed)
	}
}
