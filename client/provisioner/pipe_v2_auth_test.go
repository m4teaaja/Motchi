package provisioner

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"sync"
	"sync/atomic"
	"syscall"
	"testing"
	"time"
)

type rotatingFixtureStore struct {
	mu         sync.Mutex
	value      []byte
	failClear  atomic.Bool
	clearCalls atomic.Int32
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

func (s *rotatingFixtureStore) Clear(ctx context.Context) error {
	s.clearCalls.Add(1)
	if s.failClear.Load() {
		return errors.New("fixture clear denied")
	}
	return s.Store(ctx, nil)
}

func enrolledRotatingPipe(t *testing.T, now time.Time, meFailure func() (*http.Response, error)) (*Coordinator, *rotatingFixtureStore, []byte, *atomic.Int32) {
	return enrolledRotatingPipeWithRefreshFailure(t, now, meFailure, nil)
}

func enrolledRotatingPipeWithRefreshFailure(t *testing.T, now time.Time, meFailure, refreshFailure func() (*http.Response, error)) (*Coordinator, *rotatingFixtureStore, []byte, *atomic.Int32) {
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
			if refreshFailure != nil {
				return refreshFailure()
			}
			return v2TestResponse(http.StatusOK, struct {
				Access    string    `json:"accessToken"`
				Refresh   string    `json:"refreshToken"`
				Account   string    `json:"account"`
				Device    string    `json:"device"`
				Grants    []Channel `json:"entitlements"`
				ExpiresAt string    `json:"expiresAt"`
			}{
				Access: access, Refresh: enc64(successor), Account: grants.Account, Device: grants.Device, Grants: grants.Grants, ExpiresAt: expiry,
			})
		case "/v2/me", "/v2/sessions/current":
			if r.Header.Get("Authorization") != "Bearer "+access {
				return nil, errors.New("unexpected fixture bearer")
			}
			if r.URL.Path == "/v2/me" {
				if meFailure != nil {
					return meFailure()
				}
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
	c, store, successor, revokeCalls := enrolledRotatingPipe(t, now, nil)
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
	c, store, successor, revokeCalls := enrolledRotatingPipe(t, now, nil)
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
	c, store, _, revokeCalls := enrolledRotatingPipe(t, now, nil)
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

func TestPipeV2QueuedCancelRetiresPublishedAuthSession(t *testing.T) {
	now := time.Now().UTC()
	c, _, _, revokeCalls := enrolledRotatingPipe(t, now, nil)
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
	defer cancel()
	if err := client.SetDeadline(time.Now().Add(3 * time.Second)); err != nil {
		t.Fatal(err)
	}
	gated := &gateWriteConn{Conn: server, kind: p2Entitlements, started: make(chan struct{}), release: make(chan struct{})}
	release := sync.OnceFunc(func() { close(gated.release) })
	defer release()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, gated, c, nil, &pipeTestClock{utc: now, mono: 1, host: 4001}, nil, nil)
	}()
	sendV2Command(t, client, p2Hello, 0, 1, []byte{0, 0, 0, 0})
	expectV2Reply(t, client, p2HelloAck, 0)
	sendV2Command(t, client, p2DeviceAuth, 1, 2, []byte{2, 0, 0, 0})
	awaitPipeBarrier(t, gated.started)
	sendV2Command(t, client, p2Cancel, 1, 3, nil)
	release()
	expectV2Reply(t, client, p2Entitlements, 1)
	// A shorter deadline gives a dropped ACK a bounded assertion failure.
	if err := client.SetReadDeadline(time.Now().Add(time.Second)); err != nil {
		t.Fatal(err)
	}
	expectV2Reply(t, client, p2Cancelled, 1)
	c.mu.Lock()
	retired := c.session == nil && c.channels == nil && c.lease == nil
	c.mu.Unlock()
	if !retired || revokeCalls.Load() != 1 {
		t.Fatal("CANCELLED preceded session and lease retirement")
	}
	sendV2Command(t, client, p2Cancel, 1, 4, nil)
	sendV2Command(t, client, p2Shutdown, 0, 5, nil)
	if _, err := readPipeV2Frame(client, false); !errors.Is(err, io.EOF) {
		t.Fatalf("expected stream closure after exactly one CANCELLED: %v", err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestHTTPV2PostRotationMeFailureKeepsRetryAndRetirementCoupled(t *testing.T) {
	for _, tc := range []struct {
		name, reason string
		status       int
		failClear    bool
		want         ErrorCode
	}{
		{"429 with failed clear", "rate_limited", http.StatusTooManyRequests, true, CodeAuthentication},
		{"503 with failed clear", "not_ready", http.StatusServiceUnavailable, true, CodeAuthentication},
		{"connection reset", "", 0, false, CodeAuthentication},
		{"protected 401 with failed clear", "unauthenticated", http.StatusUnauthorized, true, CodeSessionExpired},
		{"definitive 403", "forbidden", http.StatusForbidden, false, CodeNotEntitled},
	} {
		t.Run(tc.name, func(t *testing.T) {
			meFailure := func() (*http.Response, error) {
				if tc.status == 0 {
					return nil, syscall.ECONNRESET
				}
				resp, err := v2TestResponse(tc.status, map[string]string{
					"error": tc.reason, "requestId": "0123456789abcdef0123456789abcdef",
				})
				if err != nil {
					return nil, err
				}
				switch tc.status {
				case http.StatusUnauthorized:
					resp.Header.Set("WWW-Authenticate", "Bearer")
				case http.StatusTooManyRequests, http.StatusServiceUnavailable:
					resp.Header.Set("Retry-After", "1")
				}
				return resp, nil
			}
			c, store, successor, revokeCalls := enrolledRotatingPipe(t, time.Now().UTC(), meFailure)
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			t.Cleanup(func() {
				store.failClear.Store(false)
				if err := c.Close(context.Background()); err != nil {
					t.Error(err)
				}
			})
			store.failClear.Store(tc.failClear)
			grants, err := c.Authenticate(ctx, 1, DeviceCredential{2, 0}, NewEvents())
			var f *Failure
			if len(grants) != 0 || !errors.As(err, &f) || f.Code != tc.want || f.Retryable != retryable(tc.want) {
				t.Fatalf("want failure %d and no grants, got %+v and %v", tc.want, f, grants)
			}
			stored, err := store.Load(ctx)
			if err != nil || revokeCalls.Load() != 1 || store.clearCalls.Load() != 1 {
				t.Fatal("failed grants check did not revoke access and attempt successor retirement once")
			}
			if !tc.failClear {
				if len(stored) != 0 {
					t.Fatal("successor remained after successful clear")
				}
				return
			}
			if !bytes.Equal(stored, successor) {
				t.Fatal("fixture did not retain the rotated successor after clear failed")
			}
			if _, err := c.Authenticate(ctx, 2, DeviceCredential{2, 0}, NewEvents()); !errors.As(err, &f) || f.Code != CodeStaging || store.clearCalls.Load() != 1 {
				t.Fatalf("retry was admitted before successor retirement: %+v", f)
			}
			if err := c.settleCancellation(ctx, 1, nil); err == nil || store.clearCalls.Load() != 2 {
				t.Fatal("cancellation settled without proving successor retirement")
			}
			store.failClear.Store(false)
			if err := c.settleCancellation(ctx, 1, nil); err != nil {
				t.Fatal(err)
			}
			stored, err = store.Load(ctx)
			c.mu.Lock()
			retired := c.refresh == nil && c.lease == nil
			c.mu.Unlock()
			if err != nil || len(stored) != 0 || !retired || store.clearCalls.Load() != 3 {
				t.Fatal("successful settlement did not retire the successor and release the fence")
			}
		})
	}
}

func TestHTTPV2RefreshPostFailureKeepsClassificationAndRetirementCoupled(t *testing.T) {
	for _, tc := range []struct {
		name   string
		status int
		reason string
		want   ErrorCode
	}{
		{"ambiguous result", 0, "", CodeAuthentication},
		{"definitive 401", http.StatusUnauthorized, "authentication_failed", CodeAuthentication},
		{"definitive 403", http.StatusForbidden, "forbidden", CodeNotEntitled},
	} {
		t.Run(tc.name, func(t *testing.T) {
			refreshFailure := func() (*http.Response, error) {
				if tc.status == 0 {
					return nil, syscall.ECONNRESET
				}
				resp, err := v2TestResponse(tc.status, map[string]string{
					"error": tc.reason, "requestId": "0123456789abcdef0123456789abcdef",
				})
				if err != nil {
					return nil, err
				}
				return resp, nil
			}
			now := time.Now().UTC()
			c, store, _, _ := enrolledRotatingPipeWithRefreshFailure(t, now, nil, refreshFailure)
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			t.Cleanup(func() {
				store.failClear.Store(false)
				if err := c.Close(context.Background()); err != nil {
					t.Error(err)
				}
			})
			store.failClear.Store(true)
			grants, err := c.Authenticate(ctx, 1, DeviceCredential{2, 0}, NewEvents())
			var f *Failure
			if len(grants) != 0 || !errors.As(err, &f) || f.Code != tc.want || f.Retryable != retryable(tc.want) || !f.refreshClearPending {
				t.Fatalf("want classified failure %d with pending clear and no grants, got %+v and %v", tc.want, f, grants)
			}
			if errors.As(err, &f) && (f.Code == CodeStaging || errors.Unwrap(f) != nil) {
				t.Fatalf("clear failure replaced or exposed the refresh outcome: %+v", f)
			}
			stored, err := store.Load(ctx)
			if err != nil || len(stored) != 32 || store.clearCalls.Load() != 1 {
				t.Fatal("failed refresh clear did not retain the stale secret under a pending retirement")
			}
			if _, err := c.Authenticate(ctx, 2, DeviceCredential{2, 0}, NewEvents()); !errors.As(err, &f) || f.Code != CodeStaging || store.clearCalls.Load() != 1 {
				t.Fatalf("retry was admitted before stale-secret retirement: %+v", f)
			}
			store.failClear.Store(false)
			if err := c.clearRefresh(ctx); err != nil {
				t.Fatalf("pending stale-secret retirement did not retry: %v", err)
			}
			stored, err = store.Load(ctx)
			c.mu.Lock()
			pending := c.refresh != nil
			c.mu.Unlock()
			if err != nil || len(stored) != 0 || pending || store.clearCalls.Load() != 2 {
				t.Fatal("successful clear retry did not retire stale secret and release admission fence")
			}
		})
	}
}
