package provisioner

import (
	"context"
	"errors"
	"net"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type offeredPipeFixture struct {
	c        *Coordinator
	client   net.Conn
	done     <-chan error
	stageDir string
	nonce    []byte
	released atomic.Int32
}

func offerPipeArtifact(t *testing.T, wrap func(net.Conn) net.Conn, custody V2Custody) *offeredPipeFixture {
	t.Helper()
	old := createStageFunc
	t.Cleanup(func() { createStageFunc = old })
	createStageFunc = func(_ context.Context, base, hash string) (*stagedFile, error) {
		dir := filepath.Join(base, hash)
		if err := os.Mkdir(dir, 0700); err != nil {
			return nil, err
		}
		path := filepath.Join(dir, "runtime.part")
		f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
		return &stagedFile{dir: dir, path: path, file: f}, err
	}
	now := time.Now().UTC()
	payload := []byte("fixture runtime bytes")
	digest := policy.Digest(payload)
	target := digest + ".exe"
	root := t.TempDir()
	server, client := net.Pipe()
	done := make(chan error, 1)
	fixture := &offeredPipeFixture{client: client, done: done, stageDir: filepath.Join(root, digest)}
	fixture.c = &Coordinator{
		fixture: true, service: &pipeTestService{target: target, bytes: payload},
		verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Minute)},
		root:     root, now: func() time.Time { return now }, timeout: time.Minute,
		lease: func() error { fixture.released.Add(1); return nil },
	}
	t.Cleanup(func() {
		_ = client.Close()
		if err := fixture.c.Close(context.Background()); err != nil {
			t.Error(err)
		}
	})
	if err := client.SetDeadline(time.Now().Add(5 * time.Second)); err != nil {
		t.Fatal(err)
	}
	go func() {
		err := ServePipeV2Fixture(context.Background(), wrap(server), fixture.c, func(context.Context, byte, bool) (Session, []Channel, error) {
			return Session("fixture-session"), []Channel{Stable}, nil
		}, &pipeTestClock{utc: now, mono: 1, host: 5001}, custody, nil)
		_ = server.Close()
		done <- err
	}()
	sendV2Command(t, client, p2Hello, 0, 1, []byte{0, 0, 0, 0})
	expectV2Reply(t, client, p2HelloAck, 0)
	sendV2Command(t, client, p2DeviceAuth, 1, 2, []byte{1, 0, 0, 0})
	expectV2Reply(t, client, p2Entitlements, 1)
	sendV2Command(t, client, p2Select, 2, 3, []byte{1, 0, 0, 0})
	for {
		f, err := readPipeV2Frame(client, false)
		if err != nil || f.kind == p2Error || f.generation != 2 {
			t.Fatalf("fixture did not publish an offer: %#x %v", f.kind, err)
		}
		if f.kind == p2ArtifactReady {
			fixture.nonce = f.payload[48:64]
			return fixture
		}
	}
}

func (f *offeredPipeFixture) assertCloseWaits(t *testing.T) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Millisecond)
	defer cancel()
	if err := f.c.Close(ctx); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("Close returned before Pipe custody retired: %v", err)
	}
	if _, err := os.Stat(filepath.Join(f.stageDir, "runtime.part")); err != nil || f.released.Load() != 0 {
		t.Fatalf("staging or lease released before Pipe custody retired: %v", err)
	}
}

func (f *offeredPipeFixture) assertRetired(t *testing.T) {
	t.Helper()
	if err := f.c.Close(context.Background()); err != nil {
		t.Fatalf("Close after proof of retirement: %v", err)
	}
	if _, err := os.Stat(f.stageDir); !errors.Is(err, os.ErrNotExist) || f.released.Load() != 1 {
		t.Fatalf("retired Pipe left a stage or retained the profile lease: %v", err)
	}
	if err := os.Mkdir(f.stageDir, 0700); err != nil {
		t.Fatalf("the same digest could not be staged again: %v", err)
	}
	if err := os.Remove(f.stageDir); err != nil {
		t.Fatal(err)
	}
}

func awaitPipeBarrier(t *testing.T, entered <-chan struct{}) {
	t.Helper()
	select {
	case <-entered:
	case <-time.After(2 * time.Second):
		t.Fatal("Pipe did not reach the regression barrier")
	}
}

func TestPipeV2CloseFencesConfirmAndCleansAfterRetirement(t *testing.T) {
	entered, release := make(chan struct{}), make(chan struct{})
	var once sync.Once
	resume := func() { once.Do(func() { close(release) }) }
	defer resume()
	f := offerPipeArtifact(t, func(c net.Conn) net.Conn { return c }, &blockingCustody{started: entered, release: release})
	sendV2Command(t, f.client, p2ConsumeReady, 2, 4, f.nonce)
	awaitPipeBarrier(t, entered)
	f.assertCloseWaits(t)
	resume()
	if frame, err := readPipeV2Frame(f.client, false); err == nil {
		t.Fatalf("closed generation published frame %#x", frame.kind)
	}
	if err := <-f.done; err == nil {
		t.Fatal("provider accepted consume after Close")
	}
	f.assertRetired(t)
}

func TestPipeV2CloseJoinsInFlightReadyConsumedWrite(t *testing.T) {
	entered, release := make(chan struct{}), make(chan struct{})
	var once sync.Once
	resume := func() { once.Do(func() { close(release) }) }
	defer resume()
	f := offerPipeArtifact(t, func(c net.Conn) net.Conn {
		return &gateWriteConn{Conn: c, kind: p2ReadyConsumed, started: entered, release: release}
	}, &pipeTestCustody{})
	sendV2Command(t, f.client, p2ConsumeReady, 2, 4, f.nonce)
	awaitPipeBarrier(t, entered)
	f.assertCloseWaits(t)
	resume()
	if frame, err := readPipeV2Frame(f.client, false); err == nil {
		t.Fatalf("closed generation published frame %#x", frame.kind)
	}
	if err := <-f.done; err == nil {
		t.Fatal("provider accepted interrupted READY_CONSUMED")
	}
	f.assertRetired(t)
}

type delayedProviderClock struct {
	pipeTestClock
	delay time.Duration
}

func (c delayedProviderClock) Tick() uint64 { return c.mono }

func (c delayedProviderClock) Sample() (time.Time, uint64, uint64, error) {
	time.Sleep(c.delay)
	return c.utc, c.mono, c.host, nil
}

func TestPipeV2ClockSamplingCannotExtendHostDeadline(t *testing.T) {
	server, client := net.Pipe()
	defer client.Close()
	c := &Coordinator{fixture: true}
	clock := delayedProviderClock{pipeTestClock: pipeTestClock{utc: time.Now().UTC(), mono: 1, host: 81}, delay: 120 * time.Millisecond}
	done := make(chan error, 1)
	go func() {
		err := ServePipeV2Fixture(context.Background(), server, c, pipeTestAuth, clock, nil, nil)
		_ = server.Close()
		done <- err
	}()
	if err := client.SetDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Hello, 0, 1, []byte{0, 0, 0, 0}); err == nil {
		if frame, err := readPipeV2Frame(client, false); err == nil {
			t.Fatalf("provider wrote %#x after clock sampling exhausted the host budget", frame.kind)
		}
	}
	if err := <-done; !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("expected the exhausted host budget: %v", err)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.pipe != nil {
		t.Fatal("provider admitted a connection after sampling exhausted the host budget")
	}
}

type observeWriteDeadlineConn struct {
	net.Conn
	deadline chan time.Time
}

func (c observeWriteDeadlineConn) SetWriteDeadline(deadline time.Time) error {
	c.deadline <- deadline
	return c.Conn.SetWriteDeadline(deadline)
}

func pipeTestAuth(context.Context, byte, bool) (Session, []Channel, error) {
	return Session("fixture-session"), []Channel{Stable}, nil
}

func TestPipeV2OrdinaryWriteUsesInheritedCutoff(t *testing.T) {
	server, client := net.Pipe()
	defer client.Close()
	applied := make(chan time.Time, 1)
	c := &Coordinator{fixture: true}
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(context.Background(), observeWriteDeadlineConn{server, applied}, c, pipeTestAuth,
			&pipeTestClock{utc: time.Now().UTC(), mono: 100, host: 600}, nil, nil)
	}()
	if err := client.SetDeadline(time.Now().Add(3 * time.Second)); err != nil {
		t.Fatal(err)
	}
	sendV2Command(t, client, p2Hello, 0, 1, []byte{0, 0, 0, 0})
	latest := time.Now().Add(500 * time.Millisecond)
	select {
	case actual := <-applied:
		if actual.After(latest) {
			t.Errorf("ordinary write deadline exceeded the inherited host cutoff by %v", actual.Sub(latest))
		}
	case <-time.After(time.Second):
		t.Fatal("provider never attempted HELLO_ACK")
	}
	// Withhold the read to force the ordinary write to hit its deadline.
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("blocked write reported success")
		}
	case <-time.After(time.Second):
		t.Fatal("blocked write held the provider past the host cutoff")
	}
}
