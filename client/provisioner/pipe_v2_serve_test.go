package provisioner

import (
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type pipeTestClock struct {
	utc        time.Time
	mono, host uint64
}

type blockedConsumeAckConn struct {
	net.Conn
	deadline time.Time
}

type blockingReadiness struct{ started, cancelled, release chan struct{} }

func (r blockingReadiness) CorrelatedReady(ctx context.Context, _ uint32, _ [16]byte) bool {
	close(r.started)
	select {
	case <-ctx.Done():
		close(r.cancelled)
		<-r.release
		return false
	case <-r.release:
		return true
	}
}

func (c *blockedConsumeAckConn) SetWriteDeadline(t time.Time) error {
	c.deadline = t
	return c.Conn.SetWriteDeadline(t)
}

func (c *blockedConsumeAckConn) Write(p []byte) (int, error) {
	if len(p) >= 8 && binary.LittleEndian.Uint16(p[6:8]) == p2ReadyConsumed {
		d := time.Until(c.deadline)
		if d > 0 {
			timer := time.NewTimer(d)
			defer timer.Stop()
			<-timer.C
		}
		return 0, os.ErrDeadlineExceeded
	}
	return c.Conn.Write(p)
}

func (c *pipeTestClock) Tick() uint64 { return c.mono }

func (c *pipeTestClock) Sample() (time.Time, uint64, uint64, error) {
	return c.utc, c.mono, c.host, nil
}

type elapsedPipeTestClock struct {
	start time.Time
	host  uint64
}

func (c elapsedPipeTestClock) Tick() uint64 { return uint64(time.Since(c.start) / time.Millisecond) }

func (c elapsedPipeTestClock) Sample() (time.Time, uint64, uint64, error) {
	now := time.Now()
	return now.UTC(), uint64(now.Sub(c.start) / time.Millisecond), c.host, nil
}

type pipeTestCustody struct{ calls int }

func (c *pipeTestCustody) Confirm(context.Context, *StagedArtifact, Ready) error {
	c.calls++
	return nil
}

type advancePipeClockCustody struct {
	clock   *pipeTestClock
	started chan struct{}
}

func (c advancePipeClockCustody) Confirm(_ context.Context, _ *StagedArtifact, r Ready) error {
	if c.started != nil {
		close(c.started)
	}
	c.clock.mono = r.PublicationAnchorMS + uint64(r.ValidFor/time.Millisecond)
	c.clock.utc = time.UnixMilli(int64(r.SignedExpiryUnixMS)).Add(-time.Second)
	return nil
}

type blockingCustody struct {
	started, cancelled, release chan struct{}
	once                        sync.Once
}

func (c *blockingCustody) Confirm(ctx context.Context, _ *StagedArtifact, _ Ready) error {
	c.once.Do(func() { close(c.started) })
	select {
	case <-ctx.Done():
		if c.cancelled != nil {
			close(c.cancelled)
		}
		<-c.release
	case <-c.release:
	}
	return nil
}

type gateWriteConn struct {
	net.Conn
	kind             uint16
	started, release chan struct{}
	once             sync.Once
	deadline         time.Time
	cancelAck        chan time.Time
}

func (c *gateWriteConn) SetWriteDeadline(deadline time.Time) error {
	c.deadline = deadline
	return c.Conn.SetWriteDeadline(deadline)
}

func (c *gateWriteConn) Write(p []byte) (int, error) {
	if len(p) >= 8 {
		kind := binary.LittleEndian.Uint16(p[6:8])
		if kind == c.kind {
			c.once.Do(func() { close(c.started); <-c.release })
		}
		if kind == p2Cancelled && c.cancelAck != nil {
			c.cancelAck <- c.deadline
		}
	}
	return c.Conn.Write(p)
}

func TestPipeV2CancelDuringGatedReadyWriteCleansThenAcknowledges(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	digest := hex.EncodeToString(sum[:])
	target := digest + ".exe"
	root := t.TempDir()
	var stagePath string
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.Mkdir(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
		if err != nil {
			return nil, err
		}
		stagePath = path
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	svc := &pipeTestService{target: target, bytes: payload}
	c := &Coordinator{fixture: true, service: svc, verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Minute)}, host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root: root, now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	started, release := make(chan struct{}), make(chan struct{})
	gated := &gateWriteConn{Conn: server, kind: p2ArtifactReady, started: started, release: release, cancelAck: make(chan time.Time, 1)}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	custody := &pipeTestCustody{}
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, gated, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, custody, nil)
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
	if err != nil || frame[6] != 0x08 {
		t.Fatalf("entitlements frame: %x %v", frame, err)
	}
	frames := make(chan []byte, 32)
	readerDone := make(chan error, 1)
	go func() {
		for {
			f, e := readProvider(client)
			if e != nil {
				readerDone <- e
				return
			}
			frames <- f
		}
	}()
	if err = writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	select {
	case <-started:
	case <-ctx.Done():
		t.Fatal("provider never reached gated ARTIFACT_READY write")
	}
	if err = writeController(client, p2Cancel, 2, 4, nil); err != nil {
		t.Fatal(err)
	}
	// A fully received CANCEL waits behind the blocked ARTIFACT_READY write.
	// Its ACK must spend the original budget, including the time queued here.
	latestAck := time.Now().Add(2100 * time.Millisecond)
	time.Sleep(250 * time.Millisecond)
	close(release)
	seenReady, seenCancel := false, false
	for !seenCancel {
		select {
		case f := <-frames:
			typ := binary.LittleEndian.Uint16(f[6:8])
			if typ == p2ArtifactReady {
				seenReady = true
			}
			if typ == p2Cancelled {
				seenCancel = true
				if actual := <-gated.cancelAck; actual.After(latestAck) {
					t.Errorf("queued CANCEL started a fresh cleanup window: ACK deadline exceeded original budget by %v", actual.Sub(latestAck))
				}
				if !seenReady {
					t.Fatal("CANCELLED preceded in-flight Ready write")
				}
				if _, e := os.Stat(stagePath); !errors.Is(e, os.ErrNotExist) {
					t.Fatalf("CANCELLED preceded staging cleanup: %v", e)
				}
			}
		case <-ctx.Done():
			t.Fatal("provider did not acknowledge cancellation")
		}
	}
	if custody.calls != 0 {
		t.Fatal("cancelled offer transferred custody")
	}
	if err := writeController(client, p2Shutdown, 0, 5, nil); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	_ = client.Close()
}

type pipeTestService struct {
	target string
	bytes  []byte
}

func (s *pipeTestService) AuthorizeTarget(context.Context, Session, Channel, string) (Authorization, error) {
	return Authorization{TargetName: s.target, Bundle: MetadataBundle{}}, nil
}
func (s *pipeTestService) Download(_ context.Context, _ Session, _ string, _ int64, w io.Writer) error {
	_, err := w.Write(s.bytes)
	return err
}
func (s *pipeTestService) Revoke(context.Context, Session) error { return nil }

type pipeTestVerifier struct {
	target string
	bytes  []byte
	expiry time.Time
}

func (v pipeTestVerifier) Verify(_ context.Context, r VerificationRequest) (VerifiedTarget, error) {
	return pipeTestVerified{policy.TargetIdentity{Name: v.target, SHA256: policy.Digest(v.bytes), Length: int64(len(v.bytes))}, r.Host.Channel, v.expiry, v.bytes}, nil
}

type pipeTestVerified struct {
	id      policy.TargetIdentity
	channel Channel
	expiry  time.Time
	bytes   []byte
}

func (v pipeTestVerified) TargetIdentity() policy.TargetIdentity        { return v.id }
func (v pipeTestVerified) TargetChannel() Channel                       { return v.channel }
func (v pipeTestVerified) ApplicabilityIdentity() policy.TargetIdentity { return v.id }
func (v pipeTestVerified) ApplicabilityChannel() Channel                { return v.channel }
func (v pipeTestVerified) ExpiresAt() time.Time                         { return v.expiry }
func (v pipeTestVerified) ApplicabilityExpiresAt() time.Time            { return v.expiry }
func (v pipeTestVerified) Commit(context.Context) (time.Time, error)    { return time.Now(), nil }
func (v pipeTestVerified) VerifyPayload(b []byte) error {
	if string(b) != string(v.bytes) {
		return errors.New("bytes changed")
	}
	return nil
}

func writeController(c net.Conn, kind uint16, g, seq uint32, payload []byte) error {
	return writeControllerFrames(c, makeControllerFrame(kind, g, seq, payload))
}

func makeControllerFrame(kind uint16, g, seq uint32, payload []byte) []byte {
	raw := make([]byte, pipeV2Header+len(payload))
	copy(raw, "MTSP")
	raw[4] = 2
	binary.LittleEndian.PutUint16(raw[6:8], kind)
	binary.LittleEndian.PutUint32(raw[12:16], seq)
	binary.LittleEndian.PutUint32(raw[16:20], g)
	binary.LittleEndian.PutUint32(raw[20:24], uint32(len(payload)))
	copy(raw[24:], payload)
	return raw
}

func writeControllerFrames(c net.Conn, frames ...[]byte) error {
	total := 0
	for _, frame := range frames {
		total += len(frame)
	}
	raw := make([]byte, 0, total)
	for _, frame := range frames {
		raw = append(raw, frame...)
	}
	for len(raw) > 0 {
		n, e := c.Write(raw)
		if e != nil {
			return e
		}
		raw = raw[n:]
	}
	return nil
}
func readProvider(c net.Conn) ([]byte, error) {
	var h [pipeV2Header]byte
	if _, e := io.ReadFull(c, h[:]); e != nil {
		return nil, e
	}
	n := binary.LittleEndian.Uint32(h[20:])
	if n > pipeV2MaxPayload {
		return nil, errors.New("oversize provider frame")
	}
	out := append([]byte(nil), h[:]...)
	p := make([]byte, n)
	if _, e := io.ReadFull(c, p); e != nil {
		return nil, e
	}
	return append(out, p...), nil
}

func TestPipeV2RetiredGenerationIngressFloodFaultsPair(t *testing.T) {
	server, client := net.Pipe()
	defer client.Close()
	now := time.Now().UTC()
	// These tests acquire the real lease, also again after a cancel; without a
	// staging root only Windows can do that.
	c := &Coordinator{fixture: true, service: &pipeTestService{}, host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, timeout: time.Minute, root: t.TempDir()}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, nil, nil)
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
	if frame, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(frame[6:8]) != p2Entitlements {
		t.Fatalf("expected generation-1 entitlements: %v", err)
	}
	if err := writeController(client, p2Cancel, 1, 3, nil); err != nil {
		t.Fatal(err)
	}
	if frame, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(frame[6:8]) != p2Cancelled {
		t.Fatalf("expected generation-1 cancellation: %v", err)
	}
	if err := writeController(client, p2DeviceAuth, 2, 4, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if frame, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(frame[6:8]) != p2Entitlements {
		t.Fatalf("expected generation-2 entitlements: %v", err)
	}

	// CANCEL is valid and stale after generation 1 retires. Every such ingress
	// frame still consumes generation 1's budget, and overflow faults the pair.
	flood := make([][]byte, 0, pipeV2MaxFramesPerGeneration+1)
	for i := uint32(0); i <= pipeV2MaxFramesPerGeneration; i++ {
		flood = append(flood, makeControllerFrame(p2Cancel, 1, 5+i, nil))
	}
	_ = writeControllerFrames(client, flood...)
	select {
	case err := <-done:
		if err == nil || !strings.Contains(fmt.Sprint(err), "frame_budget") {
			t.Fatalf("expected frame-budget pair fault, got %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("retired-generation frame flood did not fault the pair")
	}
}

func TestPipeV2SkippedGenerationFloodFaultsPair(t *testing.T) {
	server, client := net.Pipe()
	defer client.Close()
	now := time.Now().UTC()
	// These tests acquire the real lease, also again after a cancel; without a
	// staging root only Windows can do that.
	c := &Coordinator{fixture: true, service: &pipeTestService{}, host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, timeout: time.Minute, root: t.TempDir()}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, nil, nil)
	}()

	if err := writeController(client, p2Hello, 0, 1, []byte{0, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2DeviceAuth, 1<<20, 2, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if frame, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(frame[6:8]) != p2Entitlements {
		t.Fatalf("expected entitlements: %v", err)
	}
	// Drain whatever else the provider emits so the fault is not a write stall.
	go func() {
		for {
			if _, err := readProvider(client); err != nil {
				return
			}
		}
	}()
	// Distinct lower IDs that were never opened share one budget.
	flood := make([][]byte, 0, pipeV2MaxFramesPerGeneration+1)
	for i := uint32(0); i <= pipeV2MaxFramesPerGeneration; i++ {
		flood = append(flood, makeControllerFrame(p2Cancel, 1+i, 3+i, nil))
	}
	_ = writeControllerFrames(client, flood...)
	select {
	case err := <-done:
		if err == nil || !strings.Contains(fmt.Sprint(err), "frame_budget") {
			t.Fatalf("expected frame-budget pair fault, got %v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("skipped-generation frame flood did not fault the pair")
	}
}

type stallingService struct {
	target  string
	entered chan struct{}
	release chan struct{}
}

func (s *stallingService) AuthorizeTarget(context.Context, Session, Channel, string) (Authorization, error) {
	return Authorization{TargetName: s.target, Bundle: MetadataBundle{}}, nil
}
func (s *stallingService) Download(context.Context, Session, string, int64, io.Writer) error {
	close(s.entered)
	<-s.release
	return context.Canceled
}
func (s *stallingService) Revoke(context.Context, Session) error { return nil }

func TestPipeV2StalledWorkerIsBoundedByCancellationDeadline(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	digest := hex.EncodeToString(sum[:])
	target := digest + ".exe"
	root := t.TempDir()
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	entered, release := make(chan struct{}), make(chan struct{})
	var releaseOnce sync.Once
	releaseWorker := func() { releaseOnce.Do(func() { close(release) }) }
	t.Cleanup(releaseWorker)
	svc := &stallingService{target: target, entered: entered, release: release}
	c := &Coordinator{fixture: true, service: svc, verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Minute)}, host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root: root, now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	// Drain provider frames so the actor's ordered state writes cannot block.
	go func() {
		for {
			if _, e := readProvider(client); e != nil {
				return
			}
		}
	}()
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	// Entry barrier: prove Download actually entered before sending CANCEL, so
	// the worker is guaranteed stalled and the cancellation path (not a clean
	// early-cancel) is what the assertion observes.
	select {
	case <-entered:
	case <-ctx.Done():
		t.Fatal("worker never entered Download")
	}
	if err := writeController(client, p2Cancel, 2, 4, nil); err != nil {
		t.Fatal(err)
	}
	// The worker stalls inside Download. CANCEL must bound the actor by its own
	// cancellation deadline rather than waiting for the host deadline.
	var f *Failure
	wait := time.NewTimer(3500 * time.Millisecond)
	defer wait.Stop()
	select {
	case err := <-done:
		if !errors.As(err, &f) || f.Code != CodeStaging {
			t.Fatalf("stalled worker was not bounded by a staging failure: %v", err)
		}
	case <-wait.C:
		t.Fatal("provider waited a second cleanup window after CANCEL")
	case <-ctx.Done():
		t.Fatal("stalled worker held the connection past the cancellation deadline")
	}
	// Release the worker and join the existing drain before removing test files.
	releaseWorker()
	if err := c.Close(context.Background()); err != nil {
		t.Fatalf("drain after the stalled worker returned: %v", err)
	}
}

func TestPipeV2ConsumeAckWriteIsBoundedByOfferDeadline(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	digest := hex.EncodeToString(sum[:])
	target := digest + ".exe"
	root := t.TempDir()
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload}, verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Second)},
		host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root: root,
		now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	clock := &pipeTestClock{utc: now, mono: 100, host: 120000}
	server, client := net.Pipe()
	blocked := &blockedConsumeAckConn{Conn: server}
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, blocked, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, clock, &pipeTestCustody{}, nil)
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
	if f, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(f[6:8]) != p2Entitlements {
		t.Fatalf("entitlements: %v", err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var ready []byte
	for ready == nil {
		f, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(f[6:8]) == p2ArtifactReady {
			ready = f
		}
	}
	if err := writeController(client, p2ConsumeReady, 2, 4, ready[24+48:24+64]); err != nil {
		t.Fatal(err)
	}
	consumeStarted := time.Now()
	select {
	case err := <-done:
		var netErr interface{ Timeout() bool }
		if !errors.Is(err, os.ErrDeadlineExceeded) && !(errors.As(err, &netErr) && netErr.Timeout()) {
			t.Fatalf("blocked READY_CONSUMED write was not stopped at its offer deadline: %v", err)
		}
	case <-ctx.Done():
		t.Fatal("actor did not stop the blocked consume acknowledgement at its offer deadline")
	}
	if blocked.deadline.IsZero() || blocked.deadline.After(consumeStarted.Add(1200*time.Millisecond)) {
		t.Fatalf("READY_CONSUMED write deadline exceeded the signed one-second offer: %v", blocked.deadline.Sub(consumeStarted))
	}
}

func TestPipeV2ActorRejectsReadyConsumedAtCutoffEquality(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	target := hex.EncodeToString(sum[:]) + ".exe"
	root := t.TempDir()
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload},
		verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Hour)},
		host:     policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1},
		root:     root, now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	clock := &pipeTestClock{utc: now, mono: 100, host: 120000}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer cancel()
	done := make(chan error, 1)
	custody := advancePipeClockCustody{clock: clock, started: make(chan struct{})}
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, clock, custody, nil)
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var ready []byte
	for ready == nil {
		frame, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(frame[6:8]) == p2ArtifactReady {
			ready = frame
		}
	}
	if err := writeController(client, p2ConsumeReady, 2, 4, ready[24+48:24+64]); err != nil {
		t.Fatal(err)
	}
	select {
	case <-custody.started:
	case <-ctx.Done():
		t.Fatal("cutoff custody callback was not entered")
	}
	// Consume runs in the live actor. Custody moves the qualified monotonic
	// clock to the offer cutoff exactly; equality must prevent the ACK frame.
	frames := make(chan pipeV2Frame, 8)
	readErr := make(chan error, 1)
	go func() {
		for {
			frame, err := readPipeV2Frame(client, false)
			if err != nil {
				readErr <- err
				return
			}
			frames <- frame
		}
	}()
	select {
	case frame := <-frames:
		if frame.kind == p2ReadyConsumed {
			t.Fatal("actor acknowledged READY_CONSUMED at cutoff equality")
		}
	case err := <-readErr:
		if err == nil {
			t.Fatal("provider stream closed without a cutoff fault")
		}
	case <-ctx.Done():
		t.Fatal("actor neither rejected the cutoff nor closed the stream")
	}
	select {
	case err := <-done:
		var f *Failure
		if !errors.As(err, &f) || f.Code != CodeMetadataExpired {
			t.Fatalf("actor did not report CodeMetadataExpired after cutoff equality: %v", err)
		}
	case <-ctx.Done():
		t.Fatal("actor did not retire after rejecting cutoff equality")
	}
}

func TestPipeV2ReadinessCallbackIsAsyncAndRetainsCustodyThroughCancel(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	target := hex.EncodeToString(sum[:]) + ".exe"
	root := t.TempDir()
	var stagePath string
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		stagePath = filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(stagePath, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: stagePath, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload},
		verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Hour)},
		host:     policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1},
		root:     root, now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer cancel()
	ready := blockingReadiness{started: make(chan struct{}), cancelled: make(chan struct{}), release: make(chan struct{})}
	var releaseOnce sync.Once
	releaseWorker := func() { releaseOnce.Do(func() { close(ready.release) }) }
	t.Cleanup(releaseWorker)
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, &pipeTestCustody{}, ready)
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var offer []byte
	for offer == nil {
		f, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(f[6:8]) == p2ArtifactReady {
			offer = f
		}
	}
	if err := writeController(client, p2ConsumeReady, 2, 4, offer[24+48:24+64]); err != nil {
		t.Fatal(err)
	}
	if f, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(f[6:8]) != p2ReadyConsumed {
		t.Fatalf("consume ACK: %v", err)
	}
	if err := writeController(client, p2Outcome, 2, 5, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	select {
	case <-ready.started:
	case <-ctx.Done():
		t.Fatal("readiness callback did not start")
	}
	if err := writeController(client, p2Cancel, 2, 6, nil); err != nil {
		t.Fatal(err)
	}
	select {
	case <-ready.cancelled:
	case <-ctx.Done():
		t.Fatal("CANCEL did not cancel readiness context")
	}
	if _, err := os.Stat(stagePath); err != nil {
		t.Fatalf("staging custody released while readiness callback remained active: %v", err)
	}
	select {
	case err := <-done:
		t.Fatalf("actor retired before readiness callback settled: %v", err)
	case <-time.After(100 * time.Millisecond):
	}
	releaseWorker()
	f, err := readProvider(client)
	if err != nil || binary.LittleEndian.Uint16(f[6:8]) != p2Cancelled {
		t.Fatalf("expected CANCELLED after readiness settlement: %v", err)
	}
	if _, err := os.Stat(stagePath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("stage cleanup did not follow readiness settlement: %v", err)
	}
	if err := writeController(client, p2Shutdown, 0, 7, nil); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestPipeV2TimelyLaunchMaySettleReadinessAfterOfferExpiry(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	target := hex.EncodeToString(sum[:]) + ".exe"
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now()
	clock := elapsedPipeTestClock{start: now, host: 5_000}
	leaseReleased := make(chan struct{})
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload},
		verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(500 * time.Millisecond)},
		host:     policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1},
		root:     t.TempDir(), now: time.Now, timeout: time.Minute,
		lease: func() error { close(leaseReleased); return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	readiness := blockingReadiness{started: make(chan struct{}), cancelled: make(chan struct{}), release: make(chan struct{})}
	var releaseOnce sync.Once
	release := func() { releaseOnce.Do(func() { close(readiness.release) }) }
	t.Cleanup(release)
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, clock, &pipeTestCustody{}, readiness)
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var offer []byte
	for offer == nil {
		f, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(f[6:8]) == p2ArtifactReady {
			offer = f
		}
	}
	if err := writeController(client, p2ConsumeReady, 2, 4, offer[24+48:24+64]); err != nil {
		t.Fatal(err)
	}
	if f, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(f[6:8]) != p2ReadyConsumed {
		t.Fatalf("consume ACK: %v", err)
	}
	// Simulate image creation immediately after the timely ACK, and defer
	// readiness until the offer's monotonic cutoff has passed.
	validMS := uint64(binary.LittleEndian.Uint32(offer[24+64:]))
	signedCutoff := binary.LittleEndian.Uint64(offer[24+80:])
	publication := binary.LittleEndian.Uint64(offer[24+88:])
	time.Sleep(time.Duration(validMS) * time.Millisecond)
	_, current, host, _ := clock.Sample()
	if current < min(signedCutoff, publication+validMS) || current >= host {
		t.Fatal("fixture did not reach the interval between offer expiry and host deadline")
	}
	select {
	case <-leaseReleased:
		t.Fatal("helper retired custody before the host's outcome")
	default:
	}
	if err := writeController(client, p2Outcome, 2, 5, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	select {
	case <-readiness.started:
	case err := <-done:
		t.Fatalf("provider rejected started after offer expiry: %v", err)
	case <-ctx.Done():
		t.Fatal("readiness callback did not start")
	}
	release()
	settlement := time.NewTimer(2 * time.Second)
	defer settlement.Stop()
	select {
	case <-leaseReleased:
		stagePath := filepath.Join(c.root, hex.EncodeToString(sum[:]), "runtime.part")
		if _, err := os.Stat(stagePath); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("outcome released the lease before removing the staged file: %v", err)
		}
	case err := <-done:
		t.Fatalf("provider stopped before retiring custody: %v", err)
	case <-settlement.C:
		t.Fatal("outcome did not retire custody before SHUTDOWN")
	}
	if err := writeController(client, p2Shutdown, 0, 6, nil); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("timely launch rejected after readiness settled inside host deadline: %v", err)
		}
	case <-ctx.Done():
		t.Fatal("provider did not settle readiness before host deadline")
	}
}

func TestPipeV2CancelWaitsForConsumeCustodySettlement(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	target := hex.EncodeToString(sum[:]) + ".exe"
	root := t.TempDir()
	var stagePath string
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		stagePath = path
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload}, verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Hour)},
		host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root: root,
		now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer cancel()
	release := make(chan struct{})
	var releaseOnce sync.Once
	releaseWorker := func() { releaseOnce.Do(func() { close(release) }) }
	t.Cleanup(releaseWorker)
	custody := &blockingCustody{started: make(chan struct{}), cancelled: make(chan struct{}), release: release}
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, custody, nil)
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var ready []byte
	for ready == nil {
		f, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(f[6:8]) == p2ArtifactReady {
			ready = f
		}
	}
	if err := writeController(client, p2ConsumeReady, 2, 4, ready[24+48:24+64]); err != nil {
		t.Fatal(err)
	}
	// Keep reading from before cancellation through custody release. net.Pipe
	// otherwise lets the provider block an early ACK until after this test has
	// released the callback, masking the original ordering defect.
	type observedFrame struct {
		kind       uint16
		generation uint32
		err        error
	}
	frames := make(chan observedFrame, 16)
	readerStop := make(chan struct{})
	defer close(readerStop)
	go func() {
		for {
			f, err := readProvider(client)
			observed := observedFrame{err: err}
			if err == nil {
				observed.kind = binary.LittleEndian.Uint16(f[6:8])
				observed.generation = binary.LittleEndian.Uint32(f[16:20])
			}
			select {
			case frames <- observed:
			case <-readerStop:
				return
			}
			if err != nil {
				return
			}
		}
	}()
	select {
	case <-custody.started:
	case <-ctx.Done():
		t.Fatal("custody callback did not start")
	}
	if err := writeController(client, p2Cancel, 2, 5, nil); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Cancel, 2, 6, nil); err != nil {
		t.Fatal(err)
	}
	select {
	case <-custody.cancelled:
	case <-ctx.Done():
		t.Fatal("CANCEL did not cancel the generation-owned custody context")
	}
	select {
	case err := <-done:
		t.Fatalf("provider settled CANCEL while custody remained active: %v", err)
	case <-time.After(100 * time.Millisecond):
	}
	select {
	case f := <-frames:
		if f.err != nil || f.kind == p2Cancelled {
			t.Fatalf("provider acknowledged or closed before custody returned: %+v", f)
		}
	case <-time.After(100 * time.Millisecond):
	}
	releaseWorker()
	select {
	case f := <-frames:
		if f.err != nil || f.kind != p2Cancelled || f.generation != 2 {
			t.Fatalf("expected one correlated CANCELLED after custody retirement, got %+v", f)
		}
	case <-ctx.Done():
		t.Fatal("provider did not acknowledge settled cancellation")
	}
	if _, err := os.Stat(stagePath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("CANCELLED before stage cleanup: %v", err)
	}
	if err := writeController(client, p2Shutdown, 0, 7, nil); err != nil {
		t.Fatal(err)
	}
	select {
	case f := <-frames:
		if f.err == nil && f.kind == p2Cancelled {
			t.Fatal("provider emitted duplicate CANCELLED")
		}
	case <-time.After(50 * time.Millisecond):
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestPipeV2CancelCannotAckWhenAuthenticatorCredentialCleanupFails(t *testing.T) {
	now := time.Now().UTC()
	cleaner := &recordingCleaner{err: errors.New("cleanup denied"), auth: func(context.Context, DeviceCredential) (Session, []Channel, error) {
		return Session("rotated-access"), nil, failure(StageAuthenticate, CodeAuthentication, nil)
	}}
	c := &Coordinator{fixture: true, service: &pipeTestService{}, auth: cleaner, root: t.TempDir(), now: func() time.Time { return now }, timeout: time.Second}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, nil, &pipeTestClock{utc: now, mono: 1, host: 120000}, nil, nil)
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
	f, err := readProvider(client)
	if err != nil || binary.LittleEndian.Uint16(f[6:8]) != p2Error || binary.LittleEndian.Uint16(f[24:26]) != uint16(CodeAuthentication) {
		t.Fatalf("expected correlated authentication error before cancellation: %v", err)
	}
	if cleaner.calls != 1 {
		t.Fatalf("commit failure did not use the coordinator-owned cleaner: %d", cleaner.calls)
	}
	if err := writeController(client, p2Cancel, 1, 3, nil); err != nil {
		t.Fatal(err)
	}
	read := make(chan struct {
		frame []byte
		err   error
	}, 1)
	go func() {
		frame, readErr := readProvider(client)
		read <- struct {
			frame []byte
			err   error
		}{frame, readErr}
	}()
	select {
	case outcome := <-read:
		if outcome.err == nil && binary.LittleEndian.Uint16(outcome.frame[6:8]) == p2Cancelled {
			t.Fatal("CANCELLED acknowledged while rotated refresh credential remained")
		}
	case <-time.After(100 * time.Millisecond):
	}
	if err := <-done; err == nil {
		t.Fatal("provider did not fail closed when credential retirement remained unproven")
	}
	if cleaner.calls < 2 {
		t.Fatalf("cancellation settlement did not retry the bound cleaner: %d", cleaner.calls)
	}
}

func TestPipeV2ConsumeCancelThenRetryCanConsume(t *testing.T) {
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	payload := []byte("fixture runtime bytes")
	sum := sha256.Sum256(payload)
	digest := hex.EncodeToString(sum[:])
	target := digest + ".exe"
	root := t.TempDir()
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.MkdirAll(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_TRUNC, 0600)
		if err != nil {
			return nil, err
		}
		return &stagedFile{dir: dir, path: path, file: f, unpinDir: func() {}, unpinRoot: func() {}}, nil
	}
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload}, verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Minute)}, host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, root: root, now: func() time.Time { return now }, timeout: time.Minute, lease: func() error { return nil }}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	custody := &pipeTestCustody{}
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 100, host: 120000}, custody, nil)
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
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	authGen := func(gen, seq uint32) {
		t.Helper()
		if err := writeController(client, p2DeviceAuth, gen, seq, []byte{1, 0, 0, 0}); err != nil {
			t.Fatal(err)
		}
		f, e := readProvider(client)
		if e != nil {
			t.Fatal(e)
		}
		if binary.LittleEndian.Uint16(f[6:8]) != p2Entitlements {
			t.Fatalf("expected DEVICE_ENTITLEMENTS, got %x", f)
		}
	}
	consumeOffer := func(gen, seq uint32) {
		t.Helper()
		if err := writeController(client, p2Select, gen, seq, []byte{1, 0, 0, 0}); err != nil {
			t.Fatal(err)
		}
		var ready []byte
		for {
			f, e := readProvider(client)
			if e != nil {
				t.Fatal(e)
			}
			switch binary.LittleEndian.Uint16(f[6:8]) {
			case p2ArtifactReady:
				ready = f
			case p2Error:
				t.Fatalf("unexpected provider ERROR while awaiting offer: %x", f)
			}
			if ready != nil {
				break
			}
		}
		nonce := ready[24+48 : 24+64]
		if err := writeController(client, p2ConsumeReady, gen, seq+1, nonce); err != nil {
			t.Fatal(err)
		}
		ack, e := readProvider(client)
		if e != nil {
			t.Fatal(e)
		}
		if binary.LittleEndian.Uint16(ack[6:8]) != p2ReadyConsumed {
			t.Fatalf("expected READY_CONSUMED, got %x", ack)
		}
	}
	consumeOffer(2, 3)
	// Cancel the consumed offer, then retry a fresh generation and consume it:
	// settlement must clear the consumed flag so the next consume is admitted.
	if err := writeController(client, p2Cancel, 2, 5, nil); err != nil {
		t.Fatal(err)
	}
	cancelled, e := readProvider(client)
	if e != nil {
		t.Fatal(e)
	}
	if binary.LittleEndian.Uint16(cancelled[6:8]) != p2Cancelled {
		t.Fatalf("expected CANCELLED, got %x", cancelled)
	}
	// Retry requires fresh authentication: the cancelled generation revoked its
	// session, so selecting again without re-auth would return 302. Authenticate
	// a new generation first, then select and consume it.
	authGen(3, 6)
	consumeOffer(4, 7)
	if err := writeController(client, p2Shutdown, 0, 9, nil); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	if custody.calls != 2 {
		t.Fatalf("expected two custody confirmations, got %d", custody.calls)
	}
}

var _ = strings.Builder{}
