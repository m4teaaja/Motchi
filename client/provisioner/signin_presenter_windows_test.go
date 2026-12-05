//go:build windows

package provisioner

import (
	"context"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
	"unicode/utf16"
)

func TestSignInCodeDialogCancelClosesOwnedWindow(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	windowReady := make(chan struct{})
	closeRequested := make(chan struct{})
	destroyed := make(chan struct{})
	done := make(chan error, 1)
	go func() {
		done <- runSignInCodeDialog(ctx, func() error {
			close(windowReady)
			defer close(destroyed) // The fake dialog owner destroys its own window.
			<-closeRequested
			return ctx.Err()
		}, func() { close(closeRequested) })
	}()
	<-windowReady
	cancel()
	select {
	case err := <-done:
		if err != context.Canceled {
			t.Fatalf("expected cancellation, got %v", err)
		}
	case <-time.After(500 * time.Millisecond):
		close(closeRequested)
		<-done
		t.Fatal("CANCEL did not promptly dismiss the owned code dialog")
	}
	select {
	case <-destroyed:
	default:
		t.Fatal("dialog returned before its owner destroyed the window")
	}
}

func TestSignInCodeDialogCancelBeforeWindowExists(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	allowShow := make(chan struct{})
	showStarted := make(chan struct{})
	cancelLatched := make(chan struct{})
	windowCreated := make(chan struct{})
	done := make(chan error, 1)
	go func() {
		done <- runSignInCodeDialog(ctx, func() error {
			close(showStarted)
			<-allowShow
			select {
			case <-cancelLatched:
				return ctx.Err()
			default:
			}
			close(windowCreated)
			return nil
		}, func() { close(cancelLatched); close(allowShow) })
	}()
	<-showStarted
	cancel()
	select {
	case err := <-done:
		if err != context.Canceled {
			t.Fatalf("expected cancellation before window creation, got %v", err)
		}
	case <-time.After(500 * time.Millisecond):
		close(allowShow)
		<-done
		t.Fatal("cancel arriving before HWND creation did not release the presenter")
	}
	select {
	case <-windowCreated:
		t.Fatal("dialog window was created after cancellation was latched")
	default:
	}
}

// The dismiss loop retries until the window exists; it must not allocate a
// Windows callback per attempt (the runtime panics after a fixed number).
func TestSignInDialogDismissRetriesDoNotExhaustCallbacks(t *testing.T) {
	for range 5000 {
		if postCloseToOwnedDialog(0xFFFFFFF0) {
			t.Fatal("posted to a thread without a dialog")
		}
	}
}

// Shows the real dialog, so it runs only on request on an interactive desktop.
func TestSignInRealDialogClosesOnCancel(t *testing.T) {
	if os.Getenv("MOTCHI_UI_TEST") != "1" {
		t.Skip("set MOTCHI_UI_TEST=1 to show the real dialog")
	}
	for _, delay := range []time.Duration{0, time.Millisecond, 300 * time.Millisecond} {
		ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
		ctx, stop := context.WithCancel(ctx)
		done := make(chan error, 1)
		go func() {
			done <- (&ownedSignInPresenter{}).PresentCodes(ctx, []byte("QASTART1"), []byte("QACONF22"))
		}()
		time.Sleep(delay)
		started := time.Now()
		stop()
		select {
		case err := <-done:
			t.Logf("cancel after %v returned %v after %v", delay, err, time.Since(started))
			if err != context.Canceled {
				t.Errorf("cancel after %v: %v", delay, err)
			}
		case <-time.After(signInDialogCancelBound + time.Second):
			t.Fatalf("cancel after %v did not return", delay)
		}
		cancel()
	}
}

// A stalled native dialog still reads the UTF-16 buffers after the presenter
// gives up, so the presenter must not wipe them. The dialog goroutine wipes them
// once the native call returns.
func TestSignInStalledDialogKeepsBuffersUntilNativeCallReturns(t *testing.T) {
	const startCode, confirmCode = "Q7ZK2M9A", "B3X8WP41"
	entered := make(chan struct{})
	presenterReturned := make(chan struct{})
	seen := make(chan string, 1)
	var heldText, heldCaption []uint16
	release := make(chan struct{})
	wiped := make(chan bool, 4)
	var calls atomic.Int32
	returnedOnce := sync.OnceFunc(func() { close(presenterReturned) })
	releaseOnce := sync.OnceFunc(func() { close(release) })
	presenter := &ownedSignInPresenter{messageBox: func(text, caption []uint16, _ uint32) (uintptr, error) {
		calls.Add(1)
		heldText, heldCaption = text, caption
		close(entered)
		// Ignores cancellation: blocks until the presenter has returned, then reads
		// the buffers it was given and waits for the test to release it.
		<-presenterReturned
		seen <- decodeUTF16(text) + "|" + decodeUTF16(caption)
		<-release
		return 1, nil
	}, wiped: func(text, caption []uint16) {
		wiped <- allZeroUTF16(text) && allZeroUTF16(caption)
	}}
	t.Cleanup(func() { returnedOnce(); releaseOnce() })

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	errc := make(chan error, 1)
	go func() {
		errc <- presenter.PresentCodes(ctx, []byte(startCode), []byte(confirmCode))
	}()
	select {
	case <-entered:
	case <-time.After(5 * time.Second):
		t.Fatal("native dialog call never started")
	}
	cancel()
	var err error
	select {
	case err = <-errc:
	case <-time.After(10 * time.Second):
		t.Fatal("presenter did not return from a stalled dialog")
	}
	returnedOnce()
	if err == nil || !strings.Contains(err.Error(), "did not close promptly") {
		t.Fatalf("expected stalled dialog error, got %v", err)
	}
	var got string
	select {
	case got = <-seen:
	case <-time.After(5 * time.Second):
		t.Fatal("native dialog call did not report its buffers")
	}
	if !strings.Contains(got, "Start: "+startCode) || !strings.Contains(got, "Confirm: "+confirmCode) ||
		!strings.Contains(got, "Motchi device authorization") {
		t.Fatalf("buffers lost their content while the native call still held them: %q", got)
	}
	select {
	case <-wiped:
		t.Fatal("presenter wiped buffers while the native call still owned them")
	default:
	}
	releaseOnce()
	select {
	case zeroed := <-wiped:
		if !zeroed {
			t.Fatal("dialog goroutine returned without wiping its buffers")
		}
	case <-time.After(5 * time.Second):
		t.Fatal("dialog goroutine did not wipe its buffers after the native call returned")
	}
	// The wiped signal orders these reads after the wipe of the slices the call held.
	if len(heldText) == 0 || !allZeroUTF16(heldText) || len(heldCaption) == 0 || !allZeroUTF16(heldCaption) {
		t.Fatal("the buffers the native call held were not the ones wiped")
	}
	if calls.Load() != 1 {
		t.Fatalf("native call entered %d times, want 1", calls.Load())
	}
}

// When the context is already done, the dialog goroutine never starts, so the
// presenter owns the buffers and must wipe them itself.
func TestSignInCodeBuffersWipedWhenDialogNeverStarted(t *testing.T) {
	var calls atomic.Int32
	wiped := make(chan bool, 4)
	presenter := &ownedSignInPresenter{messageBox: func([]uint16, []uint16, uint32) (uintptr, error) {
		calls.Add(1)
		return 1, nil
	}, wiped: func(text, caption []uint16) {
		wiped <- allZeroUTF16(text) && allZeroUTF16(caption)
	}}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	cancel()
	err := presenter.PresentCodes(ctx, []byte("Q7ZK2M9A"), []byte("B3X8WP41"))
	if err != context.Canceled {
		t.Fatalf("expected cancellation before the dialog started, got %v", err)
	}
	if calls.Load() != 0 {
		t.Fatal("native dialog call ran after the context was already done")
	}
	select {
	case zeroed := <-wiped:
		if !zeroed {
			t.Fatal("presenter returned without wiping buffers the dialog never took")
		}
	default:
		t.Fatal("presenter did not wipe buffers when the dialog never started")
	}
}

func decodeUTF16(value []uint16) string {
	return string(utf16.Decode(value))
}

func allZeroUTF16(value []uint16) bool {
	for _, v := range value {
		if v != 0 {
			return false
		}
	}
	return true
}
