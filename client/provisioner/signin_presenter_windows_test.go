//go:build windows

package provisioner

import (
	"context"
	"os"
	"testing"
	"time"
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
