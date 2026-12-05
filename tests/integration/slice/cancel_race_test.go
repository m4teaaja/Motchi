package slice_test

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
)

// Startup/cancel races over the real S07 service and S06 coordinator.
//
// Contract anchors (line numbers in the repository copies):
//   - contracts/startup/PIPE_V2.md:5 header and close rules; :29 one stale-frame
//     and sequence policy; :31 provider STATE order, ERROR/ARTIFACT_READY/
//     READY_CONSUMED ordering.
//   - contracts/startup/STARTUP_V2.md:25 cancellation: one matching CANCELLED
//     after proven cleanup, cleanup deadline is the earlier of first cancellation
//     intent + 2,000 ms and the host deadline, repeated CANCEL cannot reset it.
//   - contracts/startup/STARTUP_V1.md:36-37 one terminal outcome per generation;
//     late frames dropped; :41-43 cancel prevents publication and custody.
//   - client/provisioner/pipe_v2_serve.go (cancel and shutdown handling) is read
//     only to derive the expected stop-once behaviour; the tests judge the wire.
//
// Each iteration is a subtest with its own harness (fresh service, Discord fake,
// staging root and helper), so iterations run sequentially and each provider is
// closed before the next starts (one startup owner per user).

type raceIntent int

const (
	raceAuth raceIntent = iota
	raceEntitlements
	raceMetadata
	raceTarget
	raceOffer
)

func (i raceIntent) String() string {
	return [...]string{"auth", "entitlements", "metadata", "target", "offer"}[i]
}

// Landing names are derived from observations at the moment CANCEL is written,
// never from the intended point.
const (
	raceLandAuth         = "authentication_before_browser_leg"
	raceLandEntitled     = "after_entitlements_before_select"
	raceLandMetadata     = "metadata_download_in_flight"
	raceLandTarget       = "target_download_in_flight"
	raceLandOfferPending = "after_artifact_ready_before_consume"
	raceLandUnobserved   = "unobserved"
)

// raceExpectedLanding is the landing each intended point must produce.
func raceExpectedLanding(i raceIntent) string {
	switch i {
	case raceAuth:
		return raceLandAuth
	case raceEntitlements:
		return raceLandEntitled
	case raceMetadata:
		return raceLandMetadata
	case raceTarget:
		return raceLandTarget
	}
	return raceLandOfferPending
}

// Stop-once timeline, measured from the first CANCEL, with cleanup gated.
//   - The gated window is watched for frames continuously, from the first CANCEL
//     to release.
//   - The repeated CANCEL is sent at raceRepeatAt.
//   - Normal case: release at raceReleaseAt (before the 2,000 ms cleanup deadline).
//     Exactly one CANCELLED must follow within raceCancelBound.
//   - Deadline case: the provider must close the stream at the 2,000 ms deadline
//     (between raceCloseMin and raceCloseMax) while cleanup is still gated. Only
//     then is cleanup released. A reset deadline would move that close past
//     raceCloseMax and fail.
const (
	raceRepeatAt   = 1000 * time.Millisecond
	raceReleaseAt  = 1500 * time.Millisecond
	raceCloseMin   = 1900 * time.Millisecond
	raceCloseMax   = 2500 * time.Millisecond
	raceCloseLimit = 2600 * time.Millisecond
	// raceCancelBound is the 2,000 ms cleanup deadline plus a 500 ms allowance for
	// pipe scheduling on the test host.
	raceCancelBound = 2500 * time.Millisecond
)

// raceWatchGated fails on any frame, or on end of stream, that arrives before
// until. Frames already queued are checked before the timer, so none is missed.
func raceWatchGated(t *testing.T, rc *raceConn, until time.Time, label string) {
	t.Helper()
	for {
		select {
		case f, open := <-rc.frames:
			if !open {
				t.Fatalf("stream closed while cleanup was gated (%s): %v", label, rc.endErr)
			}
			t.Fatalf("frame %#x arrived while cleanup was gated (%s), want none", f.kind, label)
		default:
		}
		left := time.Until(until)
		if left <= 0 {
			return
		}
		f, ok, err := rc.next(left)
		if err != nil {
			return
		}
		if !ok {
			t.Fatalf("stream closed while cleanup was gated (%s): %v", label, rc.endErr)
		}
		t.Fatalf("frame %#x arrived while cleanup was gated (%s), want none", f.kind, label)
	}
}

// raceAwaitDeadlineClose waits, while cleanup stays gated, for the provider to end
// the stream by itself at the cleanup deadline. Any frame before that fails. The
// wait ends at raceCloseLimit after the first CANCEL.
func raceAwaitDeadlineClose(t *testing.T, rc *raceConn, cancelAt time.Time) time.Time {
	t.Helper()
	limit := cancelAt.Add(raceCloseLimit)
	timedOut := false
	for {
		// A result already delivered wins over an expired timer: the caller
		// judges the reader's own receive time, so a delayed test goroutine
		// neither rejects a timely close nor accepts a late one.
		select {
		case f, open := <-rc.frames:
			if !open {
				return rc.endAt
			}
			t.Fatalf("frame %#x arrived while cleanup was gated before the 2,000 ms deadline close, want none", f.kind)
		default:
		}
		left := time.Until(limit)
		if timedOut || left <= 0 {
			t.Fatalf("provider did not end the stream within %v of the first CANCEL while cleanup was gated (deadline not enforced before release)", raceCloseLimit)
		}
		f, ok, err := rc.next(left)
		if err != nil {
			timedOut = true
			continue
		}
		if !ok {
			return rc.endAt
		}
		t.Fatalf("frame %#x arrived while cleanup was gated before the 2,000 ms deadline close, want none", f.kind)
	}
}

// raceGoroutineSlack is the allowance above the pre-test goroutine count after
// every subtest has closed its harness, provider and client. Shared net/http
// and testing machinery may keep one or two lazily started goroutines alive;
// anything beyond that is a per-iteration leak.
const raceGoroutineSlack = 2

type raceEnd string

const (
	raceEndRequestCancelled raceEnd = "request_cancelled"
	raceEndReleased         raceEnd = "released_by_test"
	raceEndSafetyTimeout    raceEnd = "safety_timeout"
)

// raceHold holds the first request that matches in flight until the helper
// cancels its context or the test closes release (nil means cancel only). It
// records how the request ended, so a safety timeout is a failure.
type raceHold struct {
	match     func(*http.Request) bool
	release   chan struct{}
	entered   chan struct{}
	enterOnce sync.Once
	seen      atomic.Int32
	inflight  atomic.Int32
	ends      chan raceEnd
}

func newRaceHold(match func(*http.Request) bool, release chan struct{}) *raceHold {
	return &raceHold{match: match, release: release, entered: make(chan struct{}), ends: make(chan raceEnd, 4)}
}

func (h *raceHold) serve(w http.ResponseWriter, r *http.Request, next http.Handler) bool {
	if !h.match(r) || h.seen.Add(1) != 1 {
		return false
	}
	h.inflight.Add(1)
	h.enterOnce.Do(func() { close(h.entered) })
	var end raceEnd
	select {
	case <-r.Context().Done():
		end = raceEndRequestCancelled
	case <-h.release:
		end = raceEndReleased
	case <-time.After(15 * time.Second):
		end = raceEndSafetyTimeout
	}
	h.inflight.Add(-1)
	h.ends <- end
	if end == raceEndReleased {
		next.ServeHTTP(w, r)
	} else {
		http.Error(w, "held", http.StatusServiceUnavailable)
	}
	return true
}

func racePrefix(method, prefix string) func(*http.Request) bool {
	return func(r *http.Request) bool {
		return r.Method == method && strings.HasPrefix(r.URL.Path, prefix)
	}
}

// raceProbe is the handler wrapper: holds, in-flight counts for the landing
// derivation, and a count of session revocations (one per cleanup).
type raceProbe struct {
	metaHold   *raceHold
	targetHold *raceHold
	revokeHold *raceHold
	revokes    atomic.Int32
}

func (p *raceProbe) wrap(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodDelete && r.URL.Path == "/v2/sessions/current" {
			p.revokes.Add(1)
		}
		for _, h := range []*raceHold{p.metaHold, p.targetHold, p.revokeHold} {
			if h != nil && h.serve(w, r, next) {
				return
			}
		}
		next.ServeHTTP(w, r)
	})
}

// raceGate holds the presenter's OpenAuthorization after its context is
// cancelled, so the authentication worker and the cancel cleanup stay pending.
type raceGate struct {
	release    chan struct{}
	cancelSeen chan struct{}
	seenOnce   sync.Once
	calls      atomic.Int32
	ends       chan raceEnd
}

func newRaceGate() *raceGate {
	return &raceGate{release: make(chan struct{}), cancelSeen: make(chan struct{}), ends: make(chan raceEnd, 2)}
}

// raceCtxPresenter is the shared fakePresenter with one change: OpenAuthorization
// honours its context. The shared fake ignores ctx and blocks for 25 s, which
// would make every pre-browser cancel fail on the cleanup deadline for a reason
// that is not in the product. The production presenter returns on ctx.Err().
type raceCtxPresenter struct {
	*fakePresenter
	gate *raceGate
}

func (p raceCtxPresenter) OpenAuthorization(ctx context.Context, address string) error {
	p.mu.Lock()
	p.startURL = address
	p.mu.Unlock()
	close(p.openedCh)
	select {
	case <-p.confirmDone:
		return nil
	case <-ctx.Done():
		if p.gate != nil {
			p.gate.calls.Add(1)
			p.gate.seenOnce.Do(func() { close(p.gate.cancelSeen) })
			select {
			case <-p.gate.release:
				p.gate.ends <- raceEndReleased
			case <-time.After(15 * time.Second):
				p.gate.ends <- raceEndSafetyTimeout
			}
		}
		return ctx.Err()
	case <-time.After(25 * time.Second):
		return errors.New("browser confirmation did not complete before cutoff")
	}
}

// raceHelper composes the same S06 helper as newHelperWithTrust, using the
// context-honouring presenter above.
func (h *harness) raceHelper(host policy.Host, gate *raceGate) *helperSide {
	httpClient, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: h.origin, RootCAs: h.caPool})
	if err != nil {
		h.t.Fatalf("NewHTTPClient: %v", err)
	}
	presenter := newFakePresenter()
	httpAuth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{
		HTTP: httpClient, Issuer: qaIssuer, Audience: qaAudience,
		DiscordClientID: qaAccount, RedirectURI: h.origin + "/v2/sessions/discord/callback",
		KeyStore: h.keyStore, Remembered: memRemembered{}, Presenter: raceCtxPresenter{presenter, gate},
		HWID: func(context.Context) ([]byte, error) { return []byte("qa-disposable-hwid"), nil },
	})
	if err != nil {
		h.t.Fatalf("NewHTTPV2Authenticator: %v", err)
	}
	coordinator, err := provisioner.New(httpClient, httpAuth, provisioner.ShellTrust{
		StagingRoot: h.stagingRoot, Root: h.fixture.rootID, RootBytes: h.fixture.root, Host: host, Store: h.store,
	})
	if err != nil {
		h.t.Fatalf("New coordinator: %v", err)
	}
	authFunc := func(ctx context.Context, mode byte, remember bool) (provisioner.Session, []provisioner.Channel, error) {
		rb := byte(0)
		if remember {
			rb = 1
		}
		return httpAuth.Authenticate(ctx, provisioner.DeviceCredential{mode, rb})
	}
	return &helperSide{coordinator: coordinator, httpAuth: httpAuth, presenter: presenter, custody: &fakeCustody{}, pipeClock: newPipeClock(), authFunc: authFunc}
}

// raceConn reads provider frames on its own goroutine so the test can write
// CANCEL or SHUTDOWN without deadlocking against a synchronous net.Pipe.
// timedFrame keeps the time the reader received a frame, so a frame that sat
// queued cannot be mistaken for one sent after a later step.
type timedFrame struct {
	pipeFrame
	at time.Time
}

type raceConn struct {
	pc          *pipeController
	frames      chan timedFrame
	lastAt      time.Time // receive time of the frame last returned by next
	endAt       time.Time // set by the reader before frames is closed
	stop        chan struct{}
	endErr      error
	states      []byte
	sawEntitled bool
	sawArtifact bool
}

func newRaceConn(conn net.Conn) *raceConn {
	rc := &raceConn{pc: newPipeController(conn), frames: make(chan timedFrame, 64), stop: make(chan struct{})}
	go func() {
		for {
			f, err := rc.pc.read()
			if err != nil {
				rc.endErr = err
				rc.endAt = time.Now()
				close(rc.frames)
				return
			}
			select {
			case rc.frames <- timedFrame{pipeFrame: f, at: time.Now()}:
			case <-rc.stop:
				return
			}
		}
	}()
	return rc
}

// next returns the next frame. ok is false at end of stream (endErr says why).
// err is non-nil only when no frame or end of stream arrived within d.
func (rc *raceConn) next(d time.Duration) (pipeFrame, bool, error) {
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case f, open := <-rc.frames:
		if !open {
			return pipeFrame{}, false, nil
		}
		rc.lastAt = f.at
		return f.pipeFrame, true, nil
	case <-timer.C:
		return pipeFrame{}, false, errors.New("no provider frame within bound")
	}
}

// requireCleanEnd fails unless the stream ended with a clean close. A truncated
// frame, a sequence gap or a read error must fail the case.
func (rc *raceConn) requireCleanEnd(t *testing.T) {
	t.Helper()
	if !errors.Is(rc.endErr, io.EOF) && !errors.Is(rc.endErr, net.ErrClosed) {
		t.Fatalf("stream did not end with a clean close: %v", rc.endErr)
	}
}

// expect consumes frames up to kind, recording STATE stages and the entitlement
// and offer observations. Any ERROR or other kind is a failure before the cancel.
func (rc *raceConn) expect(t *testing.T, kind uint16) pipeFrame {
	t.Helper()
	for {
		f, ok, err := rc.next(20 * time.Second)
		if err != nil {
			t.Fatalf("waiting for kind %#x: %v", kind, err)
		}
		if !ok {
			t.Fatalf("stream ended before kind %#x: %v", kind, rc.endErr)
		}
		switch f.kind {
		case fState:
			rc.states = append(rc.states, f.payload[0])
			continue
		case fProgress:
			continue
		case kind:
			if kind == fEntitlements {
				rc.sawEntitled = true
			}
			if kind == fArtifactReady {
				rc.sawArtifact = true
			}
			return f
		case fError:
			t.Fatalf("provider ERROR code %d stage %d before cancel (wanted %#x)", errorCode(f), f.payload[3], kind)
		}
		t.Fatalf("unexpected provider frame kind %#x before %#x", f.kind, kind)
	}
}

func (p *raceProbe) landing(rc *raceConn, presenterOpened bool) string {
	switch {
	case rc.sawArtifact:
		return raceLandOfferPending
	case p.targetHold != nil && p.targetHold.inflight.Load() > 0:
		return raceLandTarget
	case p.metaHold != nil && p.metaHold.inflight.Load() > 0:
		return raceLandMetadata
	case rc.sawEntitled:
		return raceLandEntitled
	case presenterOpened:
		return raceLandAuth
	}
	return raceLandUnobserved
}

type raceOutcome struct {
	intent  raceIntent
	landed  string
	latency time.Duration
	states  int
}

// raceCase selects a race (stopOnce false) or a stop-once variant. deadline means
// the gated cleanup is released after the 2,000 ms deadline.
type raceCase struct {
	intent   raceIntent
	stopOnce bool
	deadline bool
}

func (c raceCase) String() string {
	switch {
	case c.deadline:
		return "stop-once-" + c.intent.String() + "-deadline"
	case c.stopOnce:
		return "stop-once-" + c.intent.String()
	}
	return c.intent.String()
}

// acceptedClosedWrite accepts a write to an already-closed stream or a write that
// was read and dropped. Anything else, including a timeout, fails.
func acceptedClosedWrite(err error) bool {
	return err == nil || errors.Is(err, io.ErrClosedPipe)
}

func waitRaceEnd(t *testing.T, ch <-chan raceEnd, want raceEnd, label string) {
	t.Helper()
	select {
	case got := <-ch:
		if got != want {
			t.Fatalf("%s ended by %s, want %s", label, got, want)
		}
	case <-time.After(3 * time.Second):
		t.Fatalf("%s never ended", label)
	}
}

// runRaceStartup drives one fresh startup to the intended point, cancels it, and
// checks the wire.
func runRaceStartup(t *testing.T, c raceCase) raceOutcome {
	t.Helper()
	probe := &raceProbe{}
	var gate *raceGate
	var revokeRelease chan struct{}
	switch {
	case c.intent == raceMetadata:
		probe.metaHold = newRaceHold(racePrefix(http.MethodGet, "/v1/releases/metadata/"), nil)
	case c.intent == raceTarget:
		probe.targetHold = newRaceHold(racePrefix(http.MethodGet, "/v1/releases/targets/"), nil)
	case c.stopOnce && c.intent == raceEntitlements:
		revokeRelease = make(chan struct{})
		probe.revokeHold = newRaceHold(racePrefix(http.MethodDelete, "/v2/sessions/current"), revokeRelease)
	case c.stopOnce && c.intent == raceAuth:
		gate = newRaceGate()
	}
	h := newHarness(t, probe.wrap)
	host := hostForSlice()
	h.helper = h.raceHelper(host, gate)
	helper := h.helper

	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	serverConn, clientConn := net.Pipe()
	t.Cleanup(func() { _ = clientConn.Close() })
	done := make(chan error, 1)
	go func() {
		done <- provisioner.ServePipeV2Fixture(ctx, serverConn, helper.coordinator, helper.authFunc, helper.pipeClock, helper.custody, fakeReadiness{})
	}()
	rc := newRaceConn(clientConn)
	t.Cleanup(func() { close(rc.stop) })

	if err := rc.pc.write(fHello, 0, []byte{0, 0, 0, 0}); err != nil {
		t.Fatalf("HELLO: %v", err)
	}
	rc.expect(t, fHelloAck)
	if err := rc.pc.write(fDeviceAuth, 1, []byte{1, 0, 0, 0}); err != nil {
		t.Fatalf("DEVICE_AUTH: %v", err)
	}

	cancelGen := uint32(1)
	presenterOpened := false
	switch c.intent {
	case raceAuth:
		waitSliceSignal(t, helper.presenter.openedCh, "authorization opened")
		presenterOpened = true
	default:
		h.runBrowserLeg()
		presenterOpened = true
		rc.expect(t, fEntitlements)
		if c.intent != raceEntitlements {
			cancelGen = 2
			if err := rc.pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
				t.Fatalf("SELECT: %v", err)
			}
			switch c.intent {
			case raceMetadata:
				waitRaceEntered(t, probe.metaHold.entered, "metadata request")
			case raceTarget:
				waitRaceEntered(t, probe.targetHold.entered, "target request")
			case raceOffer:
				rc.expect(t, fArtifactReady)
			}
		}
	}

	// Derived from observations at the instant CANCEL is written, then compared
	// with the intended point.
	landed := probe.landing(rc, presenterOpened)
	if want := raceExpectedLanding(c.intent); landed != want {
		t.Fatalf("observed landing %q does not equal intended landing %q", landed, want)
	}
	out := raceOutcome{intent: c.intent, landed: landed, states: len(rc.states)}

	cancelAt := time.Now()
	if err := rc.pc.write(fCancel, cancelGen, nil); err != nil {
		t.Fatalf("CANCEL: %v", err)
	}

	var after []pipeFrame
	var releasedAt time.Time // stop-once only: when gated cleanup was released
	cancelled := -1
	expectedCancelled := 1
	if c.stopOnce {
		// Wait until cleanup is provably pending, then confirm no terminal frame has
		// appeared before the repeated CANCEL.
		if gate != nil {
			select {
			case <-gate.cancelSeen:
			case <-time.After(5 * time.Second):
				t.Fatal("presenter cleanup gate was never reached")
			}
		}
		if probe.revokeHold != nil {
			waitRaceEntered(t, probe.revokeHold.entered, "session revoke in cleanup")
		}
		raceWatchGated(t, rc, cancelAt.Add(raceRepeatAt), "before the repeated CANCEL")
		_ = clientConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
		err := rc.pc.write(fCancel, cancelGen, nil)
		_ = clientConn.SetWriteDeadline(time.Time{})
		if err != nil {
			t.Fatalf("repeated CANCEL while cleanup is pending: %v", err)
		}
		if c.deadline {
			// Cleanup stays gated past the 2,000 ms deadline. The provider must end
			// the stream by itself at that deadline, observed before release.
			expectedCancelled = 0
			closedAt := raceAwaitDeadlineClose(t, rc, cancelAt)
			if elapsed := closedAt.Sub(cancelAt); elapsed < raceCloseMin || elapsed > raceCloseMax {
				t.Fatalf("stream closed %v after the first CANCEL while cleanup was gated, want the 2,000 ms cleanup deadline (STARTUP_V2.md:25)", elapsed)
			}
		} else {
			// Every frame in the gated window, up to release, must be absent.
			raceWatchGated(t, rc, cancelAt.Add(raceReleaseAt), "after the repeated CANCEL, before release")
		}
		releasedAt = time.Now()
		if gate != nil {
			close(gate.release)
		}
		if revokeRelease != nil {
			close(revokeRelease)
		}
	}

	if !c.deadline {
		for cancelled < 0 {
			f, ok, err := rc.next(5 * time.Second)
			if err != nil {
				t.Fatalf("no CANCELLED after cancel at landing %q: %v", landed, err)
			}
			if !ok {
				t.Fatalf("stream closed before CANCELLED at landing %q: %v", landed, rc.endErr)
			}
			after = append(after, f)
			if f.kind == fCancelled {
				// A CANCELLED queued during the gated window must not pass.
				if c.stopOnce && rc.lastAt.Before(releasedAt) {
					t.Fatalf("CANCELLED was received %v before gated cleanup was released", releasedAt.Sub(rc.lastAt))
				}
				cancelled = len(after) - 1
				out.latency = rc.lastAt.Sub(cancelAt) // reader receive time
			}
		}
		// Cleanup proof: staging is empty at CANCELLED, before SHUTDOWN.
		assertStagingEmpty(t, h.stagingRoot)
		if err := rc.pc.write(fShutdown, 0, nil); err != nil {
			t.Fatalf("SHUTDOWN: %v", err)
		}
		if c.stopOnce {
			// Repeated SHUTDOWN: an already-closed stream or a dropped write only.
			_ = clientConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
			err := rc.pc.write(fShutdown, 0, nil)
			_ = clientConn.SetWriteDeadline(time.Time{})
			if !acceptedClosedWrite(err) {
				t.Fatalf("repeated SHUTDOWN returned %v, want closed-pipe or a dropped write", err)
			}
		}
	} else {
		// The provider ends by itself when cleanup misses the deadline.
		_ = clientConn.SetWriteDeadline(time.Time{})
	}

	// Drain to end of stream. Any frame here is late work.
	for {
		f, ok, err := rc.next(5 * time.Second)
		if err != nil {
			t.Fatalf("stream did not close: %v", err)
		}
		if !ok {
			break
		}
		if c.deadline && f.kind == fCancelled {
			t.Fatalf("CANCELLED arrived although cleanup was released after the 2,000 ms deadline: the deadline was reset or not enforced")
		}
		after = append(after, f)
	}
	rc.requireCleanEnd(t)

	if c.deadline {
		// Repeated SHUTDOWN after the provider has already ended.
		for i := 0; i < 2; i++ {
			_ = clientConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
			err := rc.pc.write(fShutdown, 0, nil)
			_ = clientConn.SetWriteDeadline(time.Time{})
			if !acceptedClosedWrite(err) {
				t.Fatalf("SHUTDOWN after deadline returned %v, want closed-pipe or a dropped write", err)
			}
		}
	}

	var serveErr error
	select {
	case serveErr = <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("provider did not stop within 5 s")
	}
	if c.deadline {
		if serveErr == nil {
			t.Fatal("cleanup past the 2,000 ms deadline returned nil, want the provider to fail the cleanup")
		}
	} else if serveErr != nil {
		t.Fatalf("provider returned error after SHUTDOWN: %v", serveErr)
	}

	// PIPE_V2.md:31 and STARTUP_V1.md:36-37: exactly one correlated terminal
	// outcome, and nothing that would publish, consume or fail after it.
	count := 0
	for i, f := range after {
		switch f.kind {
		case fCancelled:
			count++
			if f.generation != cancelGen || len(f.payload) != 0 {
				t.Fatalf("CANCELLED generation=%d length=%d, want generation %d and empty payload", f.generation, len(f.payload), cancelGen)
			}
			if i != cancelled || i != len(after)-1 {
				t.Fatalf("frame after CANCELLED at index %d of %d (landing %q)", len(after)-1, len(after), landed)
			}
		case fState, fProgress:
			if cancelled >= 0 && i > cancelled {
				t.Fatalf("late STATE/PROGRESS %#x after CANCELLED (landing %q)", f.kind, landed)
			}
		case fError, fArtifactReady, fEntitlements, fReadyConsumed:
			t.Fatalf("frame %#x after cancel at landing %q: want no terminal outcome other than CANCELLED", f.kind, landed)
		default:
			t.Fatalf("unexpected frame %#x after cancel at landing %q", f.kind, landed)
		}
	}
	if count != expectedCancelled {
		t.Fatalf("CANCELLED count=%d at landing %q, want %d", count, landed, expectedCancelled)
	}
	if cancelled >= 0 && out.latency > raceCancelBound {
		t.Fatalf("CANCELLED took %v after the first CANCEL, want within the 2,000 ms cleanup deadline plus 500 ms", out.latency)
	}
	if helper.custody.calls != 0 {
		t.Fatalf("custody confirmations=%d for a cancelled run at landing %q, want 0", helper.custody.calls, landed)
	}

	// Cleanup observed once: one session revocation for every post-entitlement
	// cancel, none before entitlements, one presenter cleanup for the auth case.
	wantRevokes := int32(1)
	if c.intent == raceAuth {
		wantRevokes = 0
	}
	if got := probe.revokes.Load(); got != wantRevokes {
		t.Fatalf("session revocations during cleanup=%d, want %d", got, wantRevokes)
	}
	if gate != nil {
		if got := gate.calls.Load(); got != 1 {
			t.Fatalf("presenter cleanup ran %d times, want 1", got)
		}
		waitRaceEnd(t, gate.ends, raceEndReleased, "presenter cleanup gate")
	}
	if probe.metaHold != nil {
		waitRaceEnd(t, probe.metaHold.ends, raceEndRequestCancelled, "held metadata request")
	}
	if probe.targetHold != nil {
		waitRaceEnd(t, probe.targetHold.ends, raceEndRequestCancelled, "held target request")
	}
	if probe.revokeHold != nil {
		waitRaceEnd(t, probe.revokeHold.ends, raceEndReleased, "held session revoke")
	}
	assertStagingEmpty(t, h.stagingRoot)
	return out
}

func waitRaceEntered(t *testing.T, ch <-chan struct{}, label string) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(20 * time.Second):
		t.Fatalf("timed out waiting for %s", label)
	}
}

// raceResidue classifies the live goroutines by stack: MemoryAudit journal
// writers and everything else. The writers belong to the QA repository only
// (newQARepo; no non-test caller of NewMemoryAudit exists and the type has no
// stop path), one per harness, so they are reported but not bounded here.
func raceResidue() (writers, other int) {
	buf := make([]byte, 4<<20)
	buf = buf[:runtime.Stack(buf, true)]
	for _, block := range strings.Split(string(buf), "\n\n") {
		if !strings.HasPrefix(strings.TrimSpace(block), "goroutine ") {
			continue
		}
		if strings.Contains(block, "(*MemoryAudit).runWriter") {
			writers++
		} else {
			other++
		}
	}
	return writers, other
}

func raceGoroutinesAtMost(limit int, wait time.Duration) (writers, other int) {
	deadline := time.Now().Add(wait)
	writers, other = raceResidue()
	for other > limit && time.Now().Before(deadline) {
		time.Sleep(50 * time.Millisecond)
		writers, other = raceResidue()
	}
	return writers, other
}

// TestSliceCancelRacesAndStopOnce runs 30 cancel races at five points (14 before
// the browser leg, which needs no browser; 4 each after entitlements, during
// metadata, during target and after ARTIFACT_READY), plus three gated stop-once
// cases. Each browser leg costs about 10 s because of the 10 s minimum poll delay
// in HTTP_V2, so the browser-leg points are kept to four iterations each. Every
// case fails unless the observed landing equals the intended one. The test fails
// unless at least three distinct landing points were actually observed.
func TestSliceCancelRacesAndStopOnce(t *testing.T) {
	start := time.Now()
	time.Sleep(100 * time.Millisecond)
	_, baseline := raceResidue()
	t.Cleanup(func() {
		bound := baseline + raceGoroutineSlack
		writers, other := raceGoroutinesAtMost(bound, 5*time.Second)
		if other > bound {
			t.Errorf("goroutines after all iterations = %d, want at most %d (baseline %d + slack %d), not counting %d QA audit writers", other, bound, baseline, raceGoroutineSlack, writers)
		} else {
			t.Logf("goroutines after all iterations = %d (baseline %d, bound %d); QA audit writers %d", other, baseline, bound, writers)
		}
	})
	plan := []struct {
		intent raceIntent
		n      int
	}{
		{raceAuth, 14}, {raceEntitlements, 4}, {raceMetadata, 4}, {raceTarget, 4}, {raceOffer, 4},
	}
	landings := map[raceIntent]map[string]int{}
	total := 0
	for _, p := range plan {
		c := raceCase{intent: p.intent}
		landings[c.intent] = map[string]int{}
		for i := 0; i < p.n; i++ {
			t.Run(fmt.Sprintf("%s-%02d", c.intent, i), func(t *testing.T) {
				out := runRaceStartup(t, c)
				landings[c.intent][out.landed]++
				total++
			})
		}
	}
	for _, c := range []raceCase{
		{intent: raceAuth, stopOnce: true},
		{intent: raceAuth, stopOnce: true, deadline: true},
		{intent: raceEntitlements, stopOnce: true},
	} {
		t.Run(c.String(), func(t *testing.T) {
			out := runRaceStartup(t, c)
			landings[c.intent][out.landed]++
		})
	}

	distinct := map[string]int{}
	for intent, byLanding := range landings {
		for landed, n := range byLanding {
			if landed != raceLandUnobserved && n > 0 {
				distinct[landed] += n
			}
			t.Logf("intended=%-12s landed=%-38s count=%d", intent, landed, n)
		}
	}
	t.Logf("race iterations completed: %d of 30; distinct landing points hit: %d; elapsed %v", total, len(distinct), time.Since(start).Round(time.Second))
	if len(distinct) < 3 {
		t.Fatalf("only %d distinct landing points were really hit, want at least 3", len(distinct))
	}
}
