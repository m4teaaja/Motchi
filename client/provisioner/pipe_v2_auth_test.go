package provisioner

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/binary"
	"errors"
	"net"
	"net/http"
	"net/url"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

type rotatingFixtureStore struct {
	mu    sync.Mutex
	value []byte
}

func (s *rotatingFixtureStore) Load(context.Context) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return bytes.Clone(s.value), nil
}

func (s *rotatingFixtureStore) Store(ctx context.Context, token []byte) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	wipe(s.value)
	s.value = bytes.Clone(token)
	return nil
}

func (s *rotatingFixtureStore) Rotate(ctx context.Context, predecessor, successor []byte) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if !bytes.Equal(s.value, predecessor) {
		return errors.New("fixture predecessor mismatch")
	}
	wipe(s.value)
	s.value = bytes.Clone(successor)
	return nil
}

func (s *rotatingFixtureStore) Clear(ctx context.Context) error { return s.Store(ctx, nil) }

func enrolledRotatingPipe(t *testing.T, now time.Time) (*Coordinator, *rotatingFixtureStore, []byte, *atomic.Int32) {
	t.Helper()
	predecessor, successor := bytes.Repeat([]byte{1}, 32), bytes.Repeat([]byte{2}, 32)
	store := &rotatingFixtureStore{value: predecessor}
	revokeCalls := &atomic.Int32{}
	origin, err := url.Parse("https://enrolled.example")
	if err != nil {
		t.Fatal(err)
	}
	access := enc64(bytes.Repeat([]byte{3}, 32))
	expiry := now.Add(time.Minute).Format("2006-01-02T15:04:05Z")
	grants := v2Me{Account: "123", Device: "acacacacacacacacacacacacacacacac", Grants: []Channel{Stable}, ExpiresAt: expiry}
	transport := &HTTPClient{origin: origin, now: func() time.Time { return now }, client: &http.Client{Timeout: time.Second}}
	transport.client.Transport = v2TestRoundTrip(func(r *http.Request) (*http.Response, error) {
		if r.URL.Host != origin.Host {
			return nil, errors.New("unexpected fixture origin")
		}
		switch r.URL.Path {
		case "/v2/device/challenges":
			return v2TestResponse(http.StatusCreated, v2Challenge{
				ID: enc64(make([]byte, 16)), Nonce: enc64(make([]byte, 32)), State: enc64(make([]byte, 32)), ExpiresAt: expiry,
			})
		case "/v2/sessions/refresh":
			return v2TestResponse(http.StatusOK, v2Session{
				Access: access, Refresh: enc64(successor), Account: grants.Account, Device: grants.Device, Grants: grants.Grants, ExpiresAt: expiry,
			})
		case "/v2/me", "/v2/sessions/current":
			if r.Header.Get("Authorization") != "Bearer "+access {
				return nil, errors.New("unexpected fixture bearer")
			}
			if r.URL.Path == "/v2/me" {
				return v2TestResponse(http.StatusOK, grants)
			}
			revokeCalls.Add(1)
			return v2TestResponse(http.StatusNoContent, nil)
		default:
			return nil, errors.New("unexpected fixture path")
		}
	})
	private := ed25519.NewKeyFromSeed(make([]byte, ed25519.SeedSize))
	auth, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{HTTP: transport, Issuer: "qa.issuer", Audience: "qa.audience",
		KeyStore: fixedKeyStore{memoryKey{private}}, Remembered: store})
	if err != nil {
		t.Fatal(err)
	}
	c, err := New(transport, auth, enrollV2TestTrust(t, &httpV2TestClock{now: now}))
	if err != nil {
		t.Fatal(err)
	}
	// Scope this in-process fixture away from a developer's real profile lease.
	c.lease = func() error { return nil }
	return c, store, successor, revokeCalls
}

func sendV2Command(t *testing.T, conn net.Conn, kind uint16, generation, seq uint32, payload []byte) {
	t.Helper()
	if err := writeController(conn, kind, generation, seq, payload); err != nil {
		t.Fatal(err)
	}
}

func expectV2Reply(t *testing.T, conn net.Conn, kind uint16, generation uint32) []byte {
	t.Helper()
	frame, err := readPipeV2Frame(conn, false)
	if err != nil || frame.kind != kind || frame.generation != generation {
		t.Fatalf("want reply %#x generation %d, got %#x generation %d: %v", kind, generation, frame.kind, frame.generation, err)
	}
	return frame.payload
}

func TestComposedPipeV2IgnoresForeignAuthenticator(t *testing.T) {
	now := time.Now().UTC()
	c, store, successor, revokeCalls := enrolledRotatingPipe(t, now)
	var foreignCalled atomic.Bool
	foreign := func(context.Context, byte, bool) (Session, []Channel, error) {
		foreignCalled.Store(true)
		return Session("foreign-fixture"), []Channel{Dev}, nil
	}
	server, client := net.Pipe()
	defer client.Close()
	if err := client.SetDeadline(time.Now().Add(4 * time.Second)); err != nil {
		t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(context.Background(), server, c, foreign, &pipeTestClock{utc: now, mono: 1, host: 4001}, nil, nil)
	}()
	sendV2Command(t, client, p2Hello, 0, 1, []byte{0, 0, 0, 0})
	expectV2Reply(t, client, p2HelloAck, 0)
	sendV2Command(t, client, p2DeviceAuth, 1, 2, []byte{2, 0, 0, 0})
	grants := expectV2Reply(t, client, p2Entitlements, 1)
	if foreignCalled.Load() || !bytes.Equal(grants, []byte{1, 1, 1}) {
		t.Error("wire authentication did not use the enrolled transport and authenticator")
	}
	sendV2Command(t, client, p2Shutdown, 0, 3, nil)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	stored, err := store.Load(context.Background())
	if err != nil || !bytes.Equal(stored, successor) || revokeCalls.Load() != 1 {
		t.Fatal("the enrolled store did not keep its published successor after access was revoked")
	}
}

func TestPipeV2CancelAfterInternalRefreshCommitClearsSuccessor(t *testing.T) {
	now := time.Now().UTC()
	c, store, successor, revokeCalls := enrolledRotatingPipe(t, now)
	ctx, stop := context.WithTimeout(context.Background(), 4*time.Second)
	defer stop()
	pipe := &pipeRun{stop: stop, done: make(chan struct{})}
	if err := c.bindPipe(pipe); err != nil {
		t.Fatal(err)
	}
	defer func() {
		close(pipe.done)
		if err := c.Close(context.Background()); err != nil {
			t.Error(err)
		}
	}()
	auth := c.auth.(*HTTPV2Authenticator)
	// The coordinator worker has finished with the real rotating store. Hold
	// wire publication and take the actor's CANCEL settlement path at that
	// exact boundary, independent of scheduler ordering.
	if _, err := c.authenticate(ctx, 1, DeviceCredential{2, 0}, auth.Authenticate, auth, NewEvents(), pipe); err != nil {
		t.Fatal(err)
	}
	if stored, err := store.Load(ctx); err != nil || !bytes.Equal(stored, successor) {
		t.Fatal("fixture did not rotate before cancellation")
	}
	c.Cancel(1)
	if err := c.settleCancellation(ctx, 1, nil); err != nil {
		t.Fatalf("CANCEL settlement failed: %v", err)
	}
	if stored, err := store.Load(ctx); err != nil || len(stored) != 0 || revokeCalls.Load() != 1 {
		t.Fatal("CANCEL settlement allowed ACK with an unpublished successor")
	}
}

type failEntitlementsConn struct{ net.Conn }

func (c failEntitlementsConn) Write(p []byte) (int, error) {
	if len(p) >= 8 && binary.LittleEndian.Uint16(p[6:8]) == p2Entitlements {
		return 0, net.ErrClosed
	}
	return c.Conn.Write(p)
}

func TestPipeV2FailedEntitlementsWriteClearsSuccessor(t *testing.T) {
	now := time.Now().UTC()
	c, store, _, revokeCalls := enrolledRotatingPipe(t, now)
	server, client := net.Pipe()
	defer client.Close()
	if err := client.SetDeadline(time.Now().Add(4 * time.Second)); err != nil {
		t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() {
		err := ServePipeV2Fixture(context.Background(), failEntitlementsConn{server}, c, nil, &pipeTestClock{utc: now, mono: 1, host: 4001}, nil, nil)
		_ = server.Close()
		done <- err
	}()
	sendV2Command(t, client, p2Hello, 0, 1, []byte{0, 0, 0, 0})
	expectV2Reply(t, client, p2HelloAck, 0)
	sendV2Command(t, client, p2DeviceAuth, 1, 2, []byte{2, 0, 0, 0})
	if _, err := readPipeV2Frame(client, false); err == nil {
		t.Fatal("entitlements unexpectedly reached the wire")
	}
	if err := <-done; !errors.Is(err, net.ErrClosed) {
		t.Fatalf("expected the injected write failure: %v", err)
	}
	if stored, err := store.Load(context.Background()); err != nil || len(stored) != 0 || revokeCalls.Load() != 1 {
		t.Fatal("failed publication left an unpublished successor")
	}
}
