package slice_test

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
)

// startPipe runs HELLO and DEVICE_AUTH (with the browser leg) and returns the
// controller plus the ENTITLEMENTS frame, ready for SELECT.
func (h *harness) startPipe(ctx context.Context, generation uint32, remember bool) (*pipeController, pipeFrame, chan error) {
	serverConn, clientConn := net.Pipe()
	pipeErr := make(chan error, 1)
	helper := h.helper
	go func() {
		pipeErr <- provisioner.ServePipeV2Fixture(ctx, serverConn, helper.coordinator, helper.authFunc, helper.pipeClock, helper.custody, fakeReadiness{})
	}()
	pc := newPipeController(clientConn)
	h.t.Cleanup(func() { _ = clientConn.Close() })
	_ = clientConn.SetDeadline(time.Now().Add(25 * time.Second))
	if err := pc.write(fHello, 0, []byte{0, 0, 0, 0}); err != nil {
		h.t.Fatalf("hello: %v", err)
	}
	if ack, err := pc.read(); err != nil || ack.kind != fHelloAck {
		h.t.Fatalf("hello ack kind=%x err=%v", ack.kind, err)
	}
	rem := byte(0)
	if remember {
		rem = 1
	}
	if err := pc.write(fDeviceAuth, generation, []byte{1, rem, 0, 0}); err != nil {
		h.t.Fatalf("device auth: %v", err)
	}
	h.runBrowserLeg()
	grants, err := pc.readUntil(fEntitlements)
	if err != nil {
		h.t.Fatalf("entitlements: %v", err)
	}
	return pc, grants, pipeErr
}

// readOffer reads frames until ARTIFACT_READY or an ERROR frame, skipping the
// intermediate STATE/PROGRESS frames that precede a successful offer.
func readOffer(pc *pipeController) (offer, errFrame pipeFrame, err error) {
	for {
		f, e := pc.readMeaningful()
		if e != nil {
			return pipeFrame{}, pipeFrame{}, e
		}
		switch f.kind {
		case fArtifactReady:
			return f, pipeFrame{}, nil
		case fError:
			return pipeFrame{}, f, nil
		default:
			return pipeFrame{}, pipeFrame{}, fmt.Errorf("unexpected provider frame kind=%x", f.kind)
		}
	}
}

func errorCode(f pipeFrame) uint16 { return binary.LittleEndian.Uint16(f.payload[:2]) }

// TestSliceAllowedStartup exercises one complete allowed startup through the
// real service and helper: challenge, browser Discord login, proof-bound poll,
// /v2/me, four metadata GETs, target GET, S05 TUF verification, staging and the
// Pipe V2 offer -> CONSUME_READY -> READY_CONSUMED handshake.
func TestSliceAllowedStartup(t *testing.T) {
	runAllowedStartup(t, newHarness(t))
}

func runAllowedStartup(t *testing.T, h *harness) {
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()

	pc, grants, pipeErr := h.startPipe(ctx, 1, false)

	// Finding S09a-1: ENTITLEMENTS result mode per PIPE_V2.md/goldens is 2
	// (browser_flow_completed) for interactive sign-in.
	if resultMode := grants.payload[0]; resultMode != 2 {
		t.Fatalf("ENTITLEMENTS result mode = %d, contract/golden require 2 (browser_flow_completed)", resultMode)
	}

	if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatalf("select: %v", err)
	}
	offer, errFrame, err := readOffer(pc)
	if err != nil {
		drainEvents(t, h)
		t.Fatalf("offer: %v", err)
	}
	if errFrame.kind == fError {
		if code := errorCode(errFrame); code == 704 {
			// Finding S09a-2: S06 singleTarget rejects the S07 assignment companion.
			t.Fatalf("unexpected CodeNoTarget (704) for signed-inventory assignment companion")
		}
		drainEvents(t, h)
		t.Fatalf("offer failed with code %d", errorCode(errFrame))
	}
	if offer.generation != 2 || len(offer.payload) != 96 {
		t.Fatalf("offer gen=%d len=%d", offer.generation, len(offer.payload))
	}
	nonce := append([]byte(nil), offer.payload[48:64]...)
	if err := pc.write(fConsumeReady, 2, nonce); err != nil {
		t.Fatalf("consume: %v", err)
	}
	consumed, err := pc.readUntil(fReadyConsumed)
	if err != nil {
		t.Fatalf("consumed: %v", err)
	}
	if string(consumed.payload) != string(nonce) {
		t.Fatalf("READY_CONSUMED nonce mismatch")
	}
	if h.helper.custody.calls != 1 {
		t.Fatalf("custody confirms = %d, want 1", h.helper.custody.calls)
	}
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown: %v", err)
	}
	if err := waitSlicePipe(t, pipeErr); err != nil {
		t.Fatalf("provider: %v", err)
	}
	targets, metadata := h.countRoutes()
	if targets != 1 || metadata != 4 {
		t.Fatalf("target/metadata requests = %d/%d, want 1/4", targets, metadata)
	}
	// Proves the handler-boundary counter used by the zero-grant check counts.
	if got := h.releaseRequests.Load(); got < 5 {
		t.Fatalf("handler observed %d release request(s), want at least 5", got)
	}
	assertStagingEmpty(t, h.stagingRoot)
}

// TestSliceZeroByteDenial drives a user with no channel role: the mapped Startup
// error is 401 (CodeNotEntitled) and zero artifact bytes are served.
func TestSliceZeroByteDenial(t *testing.T) {
	runZeroByteDenial(t, newHarness(t))
}

func runZeroByteDenial(t *testing.T, h *harness) {
	h.discord.denyChannelRoles()
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()

	pc, grants, pipeErr := h.startPipe(ctx, 1, false)
	if got := grants.payload[1]; got != 0 {
		t.Fatalf("denied grants count = %d, want 0", got)
	}
	if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatalf("select: %v", err)
	}
	errFrame, err := pc.readMeaningful()
	if err != nil {
		t.Fatalf("error frame: %v", err)
	}
	if errFrame.kind != fError {
		t.Fatalf("want ERROR, got kind %x", errFrame.kind)
	}
	if code := errorCode(errFrame); code != 401 {
		t.Fatalf("startup code = %d, want 401", code)
	}
	if stage := errFrame.payload[3]; stage != 4 {
		t.Fatalf("error stage = %d, want 4 (VerifyMetadata)", stage)
	}
	if targets, metadata := h.countRoutes(); targets != 0 || metadata != 0 {
		t.Fatalf("denial served release bytes: target/metadata requests=%d/%d", targets, metadata)
	}
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown: %v", err)
	}
	_ = waitSlicePipe(t, pipeErr)
	if got := h.releaseRequests.Load(); got != 0 {
		t.Fatalf("handler observed %d release request(s) after zero-grant shutdown, want zero", got)
	}
}

// cancelAfterByteWriter exposes one real response byte, then holds the service
// write until the helper cancels its request context.
type cancelAfterByteWriter struct {
	http.ResponseWriter
	ctx    context.Context
	result chan error
}

func (w cancelAfterByteWriter) Write(data []byte) (int, error) {
	if len(data) < 2 {
		err := errors.New("fixture payload too short for partial-body check")
		w.result <- err
		return 0, err
	}
	n, err := w.ResponseWriter.Write(data[:1])
	if err == nil {
		err = http.NewResponseController(w.ResponseWriter).Flush()
	}
	if err != nil {
		w.result <- err
		return n, err
	}
	select {
	case <-w.ctx.Done():
		err = w.ctx.Err()
	case <-time.After(5 * time.Second):
		err = errors.New("server did not observe cancellation before cutoff")
	}
	w.result <- err
	return n, err
}

// TestSliceCancellationMidDownload cancels only after one signed target byte
// has reached staging and checks that the service observes request cancellation.
func TestSliceCancellationMidDownload(t *testing.T) {
	requestClosed := make(chan error, 1)
	cancelTarget := &atomic.Bool{}
	h := newHarness(t, func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if cancelTarget.Load() && strings.HasPrefix(r.URL.Path, "/v1/releases/targets/") {
				w = cancelAfterByteWriter{ResponseWriter: w, ctx: r.Context(), result: requestClosed}
			}
			next.ServeHTTP(w, r)
		})
	})
	h.requestClosed = requestClosed
	h.cancelTarget = cancelTarget
	runCancellationMidDownload(t, h)
}

func runCancellationMidDownload(t *testing.T, h *harness) {
	requestClosed := h.requestClosed
	if requestClosed == nil {
		t.Fatal("cancellation response observer is not configured")
	}
	if h.cancelTarget != nil {
		h.cancelTarget.Store(true)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()

	pc, _, pipeErr := h.startPipe(ctx, 1, false)
	if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatalf("select: %v", err)
	}
	for {
		frame, err := pc.read()
		if err != nil {
			t.Fatalf("read download progress: %v", err)
		}
		switch frame.kind {
		case fState:
			continue
		case fProgress:
			if frame.generation != 2 || len(frame.payload) != 24 || frame.payload[0] != 5 {
				t.Fatalf("unexpected progress generation=%d length=%d", frame.generation, len(frame.payload))
			}
			if done, total := u64le(frame.payload[8:16]), u64le(frame.payload[16:24]); done != 1 || total != uint64(len(slicePayload)) {
				t.Fatalf("want exactly one staged byte and signed total %d, got %d/%d", len(slicePayload), done, total)
			}
		default:
			t.Fatalf("unexpected frame before cancellation: kind=%x", frame.kind)
		}
		break
	}

	if err := pc.write(fCancel, 2, nil); err != nil {
		t.Fatalf("cancel: %v", err)
	}
	frame, err := pc.read()
	if err != nil || frame.kind != fCancelled || frame.generation != 2 || len(frame.payload) != 0 {
		t.Fatalf("want one matched CANCELLED, got kind=%x generation=%d length=%d err=%v",
			frame.kind, frame.generation, len(frame.payload), err)
	}
	select {
	case err := <-requestClosed:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("server request cancellation: %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("no server cancellation result")
	}
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown: %v", err)
	}
	if err := waitSlicePipe(t, pipeErr); err != nil {
		t.Fatalf("provider: %v", err)
	}
	if extra, err := pc.read(); !errors.Is(err, io.EOF) && !errors.Is(err, net.ErrClosed) {
		t.Fatalf("wanted stream close after its single CANCELLED, got kind=%x err=%v", extra.kind, err)
	}
	if targets, metadata := h.countRoutes(); targets != 1 || metadata != 4 {
		t.Fatalf("cancelled target/metadata requests = %d/%d, want 1/4", targets, metadata)
	}
	if h.helper.custody.calls != 0 {
		t.Fatalf("unexpected custody confirmation: %d", h.helper.custody.calls)
	}
	assertStagingEmpty(t, h.stagingRoot)
	t.Log("one staged byte, server context canceled, one correlated acknowledgement, zero custody confirmations, staging empty")
}

// TestSliceSecondStartupDownloadsFresh runs a second startup over a fresh helper
// against the same service and asserts the target is requested again (no
// persistent cache under OD-12).
func TestSliceSecondStartupDownloadsFresh(t *testing.T) {
	runSecondStartupFresh(t, newHarness(t))
}

func runSecondStartupFresh(t *testing.T, h *harness) {
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()

	host := hostForSlice()
	run := func(generation uint32) {
		h.helper = h.newHelper(host)
		pc, _, pipeErr := h.startPipe(ctx, generation, false)
		if err := pc.write(fSelect, generation+1, []byte{3, 0, 0, 0}); err != nil {
			t.Fatalf("select: %v", err)
		}
		offer, errFrame, err := readOffer(pc)
		if err != nil {
			drainEvents(t, h)
			t.Fatalf("offer: %v", err)
		}
		if errFrame.kind == fError {
			if code := errorCode(errFrame); code == 704 {
				t.Fatalf("unexpected CodeNoTarget (704) for signed-inventory assignment companion")
			}
			drainEvents(t, h)
			t.Fatalf("offer failed with code %d", errorCode(errFrame))
		}
		nonce := append([]byte(nil), offer.payload[48:64]...)
		if err := pc.write(fConsumeReady, generation+1, nonce); err != nil {
			t.Fatalf("consume: %v", err)
		}
		if _, err := pc.readUntil(fReadyConsumed); err != nil {
			t.Fatalf("consumed: %v", err)
		}
		if err := pc.write(fShutdown, 0, nil); err != nil {
			t.Fatalf("shutdown: %v", err)
		}
		if err := waitSlicePipe(t, pipeErr); err != nil {
			t.Fatalf("provider: %v", err)
		}
	}
	run(1)
	if targets, metadata := h.countRoutes(); targets != 1 || metadata != 4 {
		t.Fatalf("first target/metadata requests = %d/%d, want 1/4", targets, metadata)
	}
	run(3)
	if targets, metadata := h.countRoutes(); targets != 1 || metadata != 4 {
		t.Fatalf("second target/metadata requests = %d/%d, want 1/4 (fresh download)", targets, metadata)
	}
	assertStagingEmpty(t, h.stagingRoot)
}

func waitSlicePipe(t *testing.T, done <-chan error) error {
	t.Helper()
	select {
	case err := <-done:
		return err
	case <-time.After(25 * time.Second):
		t.Fatal("pipe provider did not stop before deadline")
		return nil
	}
}

func hostForSlice() policy.Host {
	return policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 0}
}

func (h *harness) countRoute(route string) int {
	targets, metadata := h.countRoutes()
	if route == "release_target" {
		return targets
	}
	if route == "release_metadata" {
		return metadata
	}
	return 0
}

func (h *harness) countRoutes() (targets, metadata int) {
	for {
		select {
		case e := <-h.events:
			switch e.Route {
			case "release_target":
				targets++
			case "release_metadata":
				metadata++
			}
		default:
			return targets, metadata
		}
	}
}

func drainEvents(t *testing.T, h *harness) {
	t.Helper()
	for {
		select {
		case e := <-h.events:
			t.Logf("request event route=%s status=%d", e.Route, e.Status)
		default:
			return
		}
	}
}

func assertStagingEmpty(t *testing.T, root string) {
	t.Helper()
	entries, err := os.ReadDir(root)
	if err != nil {
		if os.IsNotExist(err) {
			return
		}
		t.Fatalf("staging read: %v", err)
	}
	for _, e := range entries {
		if strings.HasPrefix(e.Name(), "trust") {
			continue
		}
		t.Fatalf("staged artifact left behind: %s", e.Name())
	}
}
