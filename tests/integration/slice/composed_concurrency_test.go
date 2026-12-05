package slice_test

import (
	"context"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/url"
	"runtime"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
)

func startSlicePipe(h *harness, ctx context.Context) (*pipeController, chan error) {
	srv, cli := net.Pipe()
	done := make(chan error, 1)
	helper := h.helper
	go func() {
		done <- provisioner.ServePipeV2Fixture(ctx, srv, helper.coordinator, helper.authFunc, helper.pipeClock, helper.custody, fakeReadiness{})
	}()
	pc := newPipeController(cli)
	_ = cli.SetDeadline(time.Now().Add(35 * time.Second))
	h.t.Cleanup(func() { _ = cli.Close() })
	if err := pc.write(fHello, 0, []byte{0, 0, 0, 0}); err != nil {
		h.t.Fatal(err)
	}
	if _, err := pc.readUntil(fHelloAck); err != nil {
		h.t.Fatal(err)
	}
	if err := pc.write(fDeviceAuth, 1, []byte{1, 0, 0, 0}); err != nil {
		h.t.Fatal(err)
	}
	return pc, done
}

func TestSliceDiscordProviderOutagesMapFromContracts(t *testing.T) {
	for _, tc := range []struct {
		name  string
		fault discordFault
		oauth bool
	}{
		{"oauth-redemption", discordFaultOAuth, true}, {"membership", discordFaultMembership, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			h := newHarnessWithDiscordFault(t, tc.fault)
			ctx, cancel := context.WithTimeout(context.Background(), 45*time.Second)
			defer cancel()
			pc, done := startSlicePipe(h, ctx)
			if !tc.oauth {
				// Membership is first looked up at issuance, after the approval
				// that completes the normal browser leg.
				h.runBrowserLeg()
			} else {
				// Redemption fails at the first poll, so no verified-account page
				// can follow; drive the browser only up to the local confirmation.
				b := newBrowser(t, h)
				waitSliceSignal(t, h.helper.presenter.codesCh, "presenter codes")
				waitSliceSignal(t, h.helper.presenter.openedCh, "authorization open")
				startCode, confirmCode := string(h.helper.presenter.start), string(h.helper.presenter.confirm)
				if status, _, _ := b.request("GET", "/v2/sessions/discord/start", "", false); status != 200 {
					t.Fatalf("start page %d", status)
				}
				_, _, hdr := b.request("POST", "/v2/sessions/discord/start", "code="+startCode, true)
				u, err := url.Parse(hdr.Get("Location"))
				if err != nil {
					t.Fatal(err)
				}
				cb := "/v2/sessions/discord/callback?state=" + url.QueryEscape(u.Query().Get("state")) + "&iss=" + url.QueryEscape("https://discord.com") + "&code=fixture-oauth-code"
				if status, _, _ := b.request("GET", cb, "", false); status != 303 {
					t.Fatalf("callback %d", status)
				}
				if status, _, _ := b.request("POST", "/v2/sessions/discord/confirm", "code="+confirmCode, true); status != 200 {
					t.Fatalf("confirm %d", status)
				}
				close(h.helper.presenter.confirmDone)
			}
			frame, err := pc.readMeaningful()
			if err != nil || frame.kind != fError || frame.generation != 1 || len(frame.payload) != 24 {
				t.Fatalf("provider failure frame=%+v err=%v", frame, err)
			}
			// HTTP_V2.md provider outcome table: provider 5xx or unavailable at
			// redemption or membership is 503 not_ready with startup code 602
			// (STARTUP_V1.md code table: retryable). Sign-in fails in stage 2.
			if binary.LittleEndian.Uint16(frame.payload) != 602 || frame.payload[2] != 1 || frame.payload[3] != 2 {
				t.Fatalf("mapped failure=%v; want code=602 retryable stage=2", frame.payload[:4])
			}
			_ = pc.write(fShutdown, 0, nil)
			if err := waitSlicePipe(t, done); err != nil {
				t.Fatal(err)
			}
			// The same 602 could come from another temporary failure.
			if tc.oauth && h.tokenOutages.Load() == 0 {
				t.Fatal("injected token endpoint outage never fired")
			}
			if !tc.oauth && h.discord.membershipOutages.Load() == 0 {
				t.Fatal("injected membership outage never fired")
			}
			if h.releaseRequests.Load() != 0 {
				t.Fatalf("provider outage issued %d protected release requests", h.releaseRequests.Load())
			}
			assertStagingEmpty(t, h.stagingRoot)
		})
	}
}

// TestSliceSingleOwnerHandsOverAfterCancel proves that one Windows user has one
// startup owner even across separate staging roots (the non-fixture lease is
// keyed by user SID, client/provisioner/stage_windows.go acquireLease), and that
// cancelling the owner releases it for a later startup.
func TestSliceSingleOwnerHandsOverAfterCancel(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("the per-user lease is Windows behaviour; other platforms lock the staging directory")
	}
	h := newHarness(t)
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()

	first := h.helper
	pc1, done1 := startSlicePipe(h, ctx)
	h.runBrowserLeg()
	if grants, err := pc1.readUntil(fEntitlements); err != nil || len(grants.payload) < 2 || grants.payload[1] == 0 {
		t.Fatalf("first helper entitlements: frame=%+v err=%v", grants, err)
	}

	second, secondRoot := h.newIsolatedHelper(hostForSlice())
	h.helper = second
	pc2, done2 := startSlicePipe(h, ctx)
	// STARTUP_V1.md code table: 902 already_running, not retryable.
	refused, err := pc2.readMeaningful()
	if err != nil || refused.kind != fError || refused.generation != 1 || len(refused.payload) != 24 || errorCode(refused) != 902 || refused.payload[2] != 0 || refused.payload[3] != 2 {
		t.Fatalf("second owner result=%+v err=%v; want 902 nonretryable stage 2", refused, err)
	}
	_ = pc2.write(fShutdown, 0, nil)
	if err := waitSlicePipe(t, done2); err != nil {
		t.Fatalf("refused helper shutdown: %v", err)
	}

	// PIPE_V2.md: CANCEL is answered by one CANCELLED correlated by generation.
	if err := pc1.write(fCancel, 1, nil); err != nil {
		t.Fatalf("first CANCEL: %v", err)
	}
	ack, err := pc1.read()
	if err != nil || ack.kind != fCancelled || ack.generation != 1 || len(ack.payload) != 0 {
		t.Fatalf("first terminal result kind=%x generation=%d length=%d err=%v; want one correlated CANCELLED", ack.kind, ack.generation, len(ack.payload), err)
	}
	// The cancelled owner's pipe stays open: shutdown alone would also release
	// the lease and hide a CANCEL that kept it.
	third := h.newHelper(hostForSlice())
	h.helper = third
	pc3, done3 := startSlicePipe(h, ctx)
	h.runBrowserLeg()
	if _, err := pc3.readUntil(fEntitlements); err != nil {
		t.Fatalf("handover entitlements: %v", err)
	}
	if err := pc3.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatalf("handover SELECT: %v", err)
	}
	offer, terminal, err := readOffer(pc3)
	if err != nil || terminal.kind == fError || offer.kind != fArtifactReady || offer.generation != 2 || len(offer.payload) != 96 {
		t.Fatalf("handover startup failed: offer=%x error=%x err=%v", offer.kind, terminal.kind, err)
	}
	nonce := append([]byte(nil), offer.payload[48:64]...)
	if err := pc3.write(fConsumeReady, 2, nonce); err != nil {
		t.Fatalf("handover CONSUME_READY: %v", err)
	}
	if ready, err := pc3.readUntil(fReadyConsumed); err != nil || ready.generation != 2 || string(ready.payload) != string(nonce) {
		t.Fatalf("handover READY_CONSUMED: frame=%+v err=%v", ready, err)
	}
	if err := pc3.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("handover SHUTDOWN: %v", err)
	}
	if err := waitSlicePipe(t, done3); err != nil {
		t.Fatalf("handover shutdown: %v", err)
	}
	if err := pc1.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("first SHUTDOWN: %v", err)
	}
	if err := waitSlicePipe(t, done1); err != nil {
		t.Fatalf("cancelled helper did not stop cleanly: %v", err)
	}
	if frame, err := pc1.read(); !errors.Is(err, io.EOF) && !errors.Is(err, net.ErrClosed) {
		t.Fatalf("first helper emitted frame %x after CANCELLED: %v", frame.kind, err)
	}

	if first.custody.calls != 0 || second.custody.calls != 0 || third.custody.calls != 1 {
		t.Fatalf("custody confirmations=%d/%d/%d, want 0/0/1", first.custody.calls, second.custody.calls, third.custody.calls)
	}
	assertStagingEmpty(t, h.stagingRoot)
	assertStagingEmpty(t, secondRoot)
}
func TestSliceSameStagingRootHasSingleOwner(t *testing.T) {
	h := newHarness(t)
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	first := h.helper
	srv, cli := net.Pipe()
	defer cli.Close()
	done := make(chan error, 1)
	go func() {
		done <- provisioner.ServePipeV2Fixture(ctx, srv, first.coordinator, first.authFunc, first.pipeClock, first.custody, fakeReadiness{})
	}()
	pc := newPipeController(cli)
	if err := pc.write(fHello, 0, []byte{0, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if _, err := pc.readUntil(fHelloAck); err != nil {
		t.Fatal(err)
	}
	if err := pc.write(fDeviceAuth, 1, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	waitSliceSignal(t, first.presenter.codesCh, "first helper active")
	// An independent coordinator on the already owned root fails at its
	// first operation with contract code 902, stage 2, retryable=false.
	second := h.newHelper(hostForSlice())
	srv2, cli2 := net.Pipe()
	defer cli2.Close()
	done2 := make(chan error, 1)
	go func() {
		done2 <- provisioner.ServePipeV2Fixture(ctx, srv2, second.coordinator, second.authFunc, second.pipeClock, second.custody, fakeReadiness{})
	}()
	p2 := newPipeController(cli2)
	_ = p2.write(fHello, 0, []byte{0, 0, 0, 0})
	_, _ = p2.readUntil(fHelloAck)
	_ = p2.write(fDeviceAuth, 1, []byte{1, 0, 0, 0})
	frame, err := p2.readMeaningful()
	if err != nil || frame.kind != fError || frame.generation != 1 || len(frame.payload) != 24 || errorCode(frame) != 902 || frame.payload[2] != 0 || frame.payload[3] != 2 {
		t.Fatalf("same-root result=%+v err=%v; want 902 nonretryable stage 2", frame, err)
	}
	_ = p2.write(fShutdown, 0, nil)
	if err := waitSlicePipe(t, done2); err != nil {
		t.Fatal(err)
	}
	h.helper = first
	h.runBrowserLeg()
	if _, err := pc.readUntil(fEntitlements); err != nil {
		t.Fatalf("first owner lost auth: %v", err)
	}
	if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	offer, terminal, err := readOffer(pc)
	if err != nil || offer.kind != fArtifactReady || terminal.kind == fError {
		t.Fatalf("first owner completion offer=%x error=%x err=%v", offer.kind, terminal.kind, err)
	}
	nonce := offer.payload[48:64]
	_ = pc.write(fConsumeReady, 2, nonce)
	if _, err := pc.readUntil(fReadyConsumed); err != nil {
		t.Fatal(err)
	}
	_ = pc.write(fShutdown, 0, nil)
	if err := waitSlicePipe(t, done); err != nil {
		t.Fatal(err)
	}
	assertStagingEmpty(t, h.stagingRoot)
}
