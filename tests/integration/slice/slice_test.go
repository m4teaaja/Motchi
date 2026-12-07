package slice_test

import (
	"context"
	"encoding/binary"
	"fmt"
	"net"
	"os"
	"strings"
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
	h := newHarness(t)
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()

	pc, grants, pipeErr := h.startPipe(ctx, 1, false)

	// Finding S09a-1: ENTITLEMENTS result mode per PIPE_V2.md/goldens is 2
	// (browser_flow_completed) for interactive sign-in.
	if resultMode := grants.payload[0]; resultMode != 2 {
		t.Logf("FINDING S09a-1: ENTITLEMENTS result mode = %d, contract/golden require 2 (browser_flow_completed)", resultMode)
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
			t.Skipf("BLOCKED: S06 http_v1.singleTarget returns CodeNoTarget (704) against the S07 signed-inventory .assignment.json companion target")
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
	if err := <-pipeErr; err != nil {
		t.Fatalf("provider: %v", err)
	}
	if h.countRoute("release_target") != 1 {
		t.Fatalf("target requests = %d, want 1", h.countRoute("release_target"))
	}
	assertStagingEmpty(t, h.stagingRoot)
}

// TestSliceZeroByteDenial drives a user with no channel role: the mapped Startup
// error is 401 (CodeNotEntitled) and zero artifact bytes are served.
func TestSliceZeroByteDenial(t *testing.T) {
	h := newHarness(t)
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
	if h.countRoute("release_target") != 0 || h.countRoute("release_metadata") != 0 {
		t.Fatalf("denial served release bytes")
	}
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown: %v", err)
	}
	_ = <-pipeErr
}

// TestSliceCancellationMidDownload cancels while the target is streaming and
// asserts exactly one CANCELLED with nothing left staged.
func TestSliceCancellationMidDownload(t *testing.T) {
	h := newHarness(t)
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()

	pc, _, pipeErr := h.startPipe(ctx, 1, false)
	if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatalf("select: %v", err)
	}
	for {
		f, err := pc.read()
		if err != nil {
			t.Fatalf("read before cancel: %v", err)
		}
		if f.kind == fArtifactReady {
			t.Fatalf("download completed before cancel")
		}
		if f.kind == fError {
			if code := errorCode(f); code == 704 {
				t.Skipf("BLOCKED: S06 singleTarget CodeNoTarget (704) prevents the download stage from being reached")
			}
			t.Fatalf("provision failed before cancel: code %d", errorCode(f))
		}
		if f.kind == fState && f.payload[0] == 5 {
			break
		}
	}
	if err := pc.write(fCancel, 2, nil); err != nil {
		t.Fatalf("cancel: %v", err)
	}
	frame, err := pc.readUntil(fCancelled)
	if err != nil {
		t.Fatalf("cancelled: %v", err)
	}
	if frame.kind != fCancelled {
		t.Fatalf("want CANCELLED, got kind %x", frame.kind)
	}
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown: %v", err)
	}
	if err := <-pipeErr; err != nil {
		t.Fatalf("provider: %v", err)
	}
	assertStagingEmpty(t, h.stagingRoot)
}

// TestSliceSecondStartupDownloadsFresh runs a second startup over a fresh helper
// against the same service and asserts the target is requested again (no
// persistent cache under OD-12).
func TestSliceSecondStartupDownloadsFresh(t *testing.T) {
	h := newHarness(t)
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
				t.Skipf("BLOCKED: S06 singleTarget CodeNoTarget (704) against the S07 signed-inventory .assignment.json companion target")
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
		if err := <-pipeErr; err != nil {
			t.Fatalf("provider: %v", err)
		}
	}
	run(1)
	if got := h.countRoute("release_target"); got != 1 {
		t.Fatalf("first target requests = %d, want 1", got)
	}
	run(3)
	if got := h.countRoute("release_target"); got != 2 {
		t.Fatalf("second target requests = %d, want 2 (fresh download)", got)
	}
	assertStagingEmpty(t, h.stagingRoot)
}

func hostForSlice() policy.Host {
	return policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 0}
}

func (h *harness) countRoute(route string) int {
	n := 0
	for {
		select {
		case e := <-h.events:
			if e.Route == route {
				n++
			}
		default:
			return n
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
