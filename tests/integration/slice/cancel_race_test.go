package slice_test

import (
	"context"
	"errors"
	"fmt"
	"net"
	"net/http"
	"runtime"
	"strings"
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

// raceGoroutineSlack is the allowance above the pre-test goroutine count after
// every subtest has closed its harness, provider and client. Shared net/http
// and testing machinery may keep one or two lazily started goroutines alive;
// anything beyond that is a per-iteration leak.
const raceGoroutineSlack = 2

// raceProbe is the handler wrapper. It holds the first metadata or target
// request in flight until the helper cancels its context, and exposes the
// in-flight counts that the landing derivation reads.
type raceProbe struct {
	holdMeta, holdTarget bool
	metaHeld, targetHeld atomic.Bool
	metaInflight         atomic.Int32
	targetInflight       atomic.Int32
	metaEntered          chan struct{}
	targetEntered        chan struct{}
}

func newRaceProbe(intent raceIntent) *raceProbe {
	return &raceProbe{
		holdMeta:      intent == raceMetadata,
		holdTarget:    intent == raceTarget,
		metaEntered:   make(chan struct{}, 1),
		targetEntered: make(chan struct{}, 1),
	}
}

func (p *raceProbe) wrap(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case p.holdMeta && strings.HasPrefix(r.URL.Path, "/v1/releases/metadata/") && p.metaHeld.CompareAndSwap(false, true):
			p.metaInflight.Add(1)
			p.metaEntered <- struct{}{}
			select {
			case <-r.Context().Done():
			case <-time.After(15 * time.Second):
			}
			p.metaInflight.Add(-1)
			http.Error(w, "held", http.StatusServiceUnavailable)
			return
		case p.holdTarget && strings.HasPrefix(r.URL.Path, "/v1/releases/targets/") && p.targetHeld.CompareAndSwap(false, true):
			p.targetInflight.Add(1)
			p.targetEntered <- struct{}{}
			select {
			case <-r.Context().Done():
			case <-time.After(15 * time.Second):
			}
			p.targetInflight.Add(-1)
			http.Error(w, "held", http.StatusServiceUnavailable)
			return
		}
		next.ServeHTTP(w, r)
	})
}

// raceCtxPresenter is the shared fakePresenter with one change: OpenAuthorization
// honours its context. The shared fake ignores ctx and blocks for 25 s, which
// would make every pre-browser cancel fail on the cleanup deadline for a reason
// that is not in the product. The production presenter returns on ctx.Err().
type raceCtxPresenter struct{ *fakePresenter }

func (p raceCtxPresenter) OpenAuthorization(ctx context.Context, address string) error {
	p.mu.Lock()
	p.startURL = address
	p.mu.Unlock()
	close(p.openedCh)
	select {
	case <-p.confirmDone:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	case <-time.After(25 * time.Second):
		return errors.New("browser confirmation did not complete before cutoff")
	}
}

// raceHelper composes the same S06 helper as newHelperWithTrust, using the
// context-honouring presenter above.
func (h *harness) raceHelper(host policy.Host) *helperSide {
	httpClient, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: h.origin, RootCAs: h.caPool})
	if err != nil {
		h.t.Fatalf("NewHTTPClient: %v", err)
	}
	presenter := newFakePresenter()
	httpAuth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{
		HTTP: httpClient, Issuer: qaIssuer, Audience: qaAudience,
		DiscordClientID: qaAccount, RedirectURI: h.origin + "/v2/sessions/discord/callback",
		KeyStore: h.keyStore, Remembered: memRemembered{}, Presenter: raceCtxPresenter{presenter},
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
type raceConn struct {
	pc          *pipeController
	frames      chan pipeFrame
	stop        chan struct{}
	endErr      error
	states      []byte
	sawEntitled bool
	sawArtifact bool
}

func newRaceConn(conn net.Conn) *raceConn {
	rc := &raceConn{pc: newPipeController(conn), frames: make(chan pipeFrame, 64), stop: make(chan struct{})}
	go func() {
		for {
			f, err := rc.pc.read()
			if err != nil {
				rc.endErr = err
				close(rc.frames)
				return
			}
			select {
			case rc.frames <- f:
			case <-rc.stop:
				return
			}
		}
	}()
	return rc
}

func (rc *raceConn) next(d time.Duration) (pipeFrame, bool, error) {
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case f, open := <-rc.frames:
		if !open {
			return pipeFrame{}, false, nil
		}
		return f, true, nil
	case <-timer.C:
		return pipeFrame{}, false, errors.New("no provider frame within bound")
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
	case p.targetInflight.Load() > 0:
		return raceLandTarget
	case p.metaInflight.Load() > 0:
		return raceLandMetadata
	case rc.sawEntitled:
		return raceLandEntitled
	case presenterOpened:
		return raceLandAuth
	}
	return raceLandUnobserved
}

type raceOutcome struct {
	intent     raceIntent
	landed     string
	latency    time.Duration
	states     int
	windowWork int
}

// runRaceStartup drives one fresh startup to the intended point, cancels it, and
// checks the wire. With repeat set, CANCEL and SHUTDOWN are sent twice (stop-once).
func runRaceStartup(t *testing.T, intent raceIntent, repeat bool) raceOutcome {
	t.Helper()
	probe := newRaceProbe(intent)
	h := newHarness(t, probe.wrap)
	host := hostForSlice()
	h.helper = h.raceHelper(host)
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
	switch intent {
	case raceAuth:
		waitSliceSignal(t, helper.presenter.openedCh, "authorization opened")
		presenterOpened = true
	default:
		h.runBrowserLeg()
		presenterOpened = true
		rc.expect(t, fEntitlements)
		if intent != raceEntitlements {
			cancelGen = 2
			if err := rc.pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
				t.Fatalf("SELECT: %v", err)
			}
			switch intent {
			case raceMetadata:
				waitRaceEntered(t, probe.metaEntered, "metadata request")
			case raceTarget:
				waitRaceEntered(t, probe.targetEntered, "target request")
			case raceOffer:
				rc.expect(t, fArtifactReady)
			}
		}
	}

	// Derived from observations at the instant CANCEL is written.
	landed := probe.landing(rc, presenterOpened)
	out := raceOutcome{intent: intent, landed: landed, states: len(rc.states)}

	cancelAt := time.Now()
	if err := rc.pc.write(fCancel, cancelGen, nil); err != nil {
		t.Fatalf("CANCEL: %v", err)
	}
	if repeat {
		_ = clientConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
		if err := rc.pc.write(fCancel, cancelGen, nil); err != nil {
			t.Fatalf("duplicate CANCEL: %v", err)
		}
		_ = clientConn.SetWriteDeadline(time.Time{})
	}

	var after []pipeFrame
	cancelledAt := -1
	for cancelledAt < 0 {
		f, ok, err := rc.next(5 * time.Second)
		if err != nil {
			t.Fatalf("no CANCELLED after cancel at landing %q: %v", landed, err)
		}
		if !ok {
			t.Fatalf("stream closed before CANCELLED at landing %q: %v", landed, rc.endErr)
		}
		after = append(after, f)
		if f.kind == fCancelled {
			cancelledAt = len(after) - 1
			out.latency = time.Since(cancelAt)
		}
	}

	if err := rc.pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("SHUTDOWN: %v", err)
	}
	if repeat {
		// A closed stream refuses this write; a stream still open reads and drops it.
		// Either outcome is acceptable, and neither may produce a frame.
		_ = clientConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
		_ = rc.pc.write(fShutdown, 0, nil)
		_ = clientConn.SetWriteDeadline(time.Time{})
	}
	// Drain to end of stream. Any frame here is late work after CANCELLED.
	for {
		f, ok, err := rc.next(5 * time.Second)
		if err != nil {
			t.Fatalf("stream did not close after SHUTDOWN: %v", err)
		}
		if !ok {
			break
		}
		after = append(after, f)
	}
	select {
	case serveErr := <-done:
		if serveErr != nil {
			t.Fatalf("provider returned error after SHUTDOWN: %v", serveErr)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("provider did not stop within 5 s of SHUTDOWN")
	}

	// PIPE_V2.md:31 and STARTUP_V1.md:36-37: exactly one correlated terminal
	// outcome, and nothing that would publish, consume or fail after it.
	cancelled := 0
	for i, f := range after {
		switch f.kind {
		case fCancelled:
			cancelled++
			if f.generation != cancelGen || len(f.payload) != 0 {
				t.Fatalf("CANCELLED generation=%d length=%d, want generation %d and empty payload", f.generation, len(f.payload), cancelGen)
			}
			if i != cancelledAt || i != len(after)-1 {
				t.Fatalf("frame %#x after CANCELLED at index %d of %d (landing %q)", after[len(after)-1].kind, len(after)-1, len(after), landed)
			}
		case fState, fProgress:
			if i > cancelledAt && cancelledAt >= 0 {
				t.Fatalf("late STATE/PROGRESS %#x after CANCELLED (landing %q)", f.kind, landed)
			}
			out.windowWork++
		case fError, fArtifactReady, fEntitlements, fReadyConsumed:
			t.Fatalf("frame %#x after cancel at landing %q: want no terminal outcome other than CANCELLED", f.kind, landed)
		default:
			t.Fatalf("unexpected frame %#x after cancel at landing %q", f.kind, landed)
		}
	}
	if cancelled != 1 {
		t.Fatalf("CANCELLED count=%d at landing %q, want exactly 1", cancelled, landed)
	}
	if out.latency > 2500*time.Millisecond {
		t.Fatalf("CANCELLED took %v after CANCEL, want within the 2,000 ms cleanup deadline plus 500 ms", out.latency)
	}
	if helper.custody.calls != 0 {
		t.Fatalf("custody confirmations=%d for a cancelled run at landing %q, want 0", helper.custody.calls, landed)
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

// TestSliceCancelRacesAndStopOnce runs 30 cancel races at four points (14 before
// the browser leg, which needs no browser; 4 each after entitlements, during
// metadata, during target and after ARTIFACT_READY), plus a stop-once check at two
// points. Each browser leg costs about 10 s because of the 10 s minimum poll
// delay in HTTP_V2, so the browser-leg points are kept to four iterations each.
// It fails unless at least three distinct landing points were actually observed.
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
		intent := p.intent
		landings[intent] = map[string]int{}
		for i := 0; i < p.n; i++ {
			t.Run(fmt.Sprintf("%s-%02d", intent, i), func(t *testing.T) {
				out := runRaceStartup(t, intent, false)
				landings[intent][out.landed]++
				total++
			})
		}
	}
	for _, intent := range []raceIntent{raceAuth, raceOffer} {
		t.Run("stop-once-"+intent.String(), func(t *testing.T) {
			runRaceStartup(t, intent, true)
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
