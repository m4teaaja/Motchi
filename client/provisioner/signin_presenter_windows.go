//go:build windows

package provisioner

import (
	"context"
	"errors"
	"net/url"
	"runtime"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unicode/utf16"
	"unsafe"
)

type ownedSignInPresenter struct {
	origin *url.URL
	// Test seams, nil in production. messageBox replaces the native dialog call;
	// wiped observes the buffers on the goroutine that just wiped them.
	messageBox func(text, caption []uint16, millis uint32) (uintptr, error)
	wiped      func(text, caption []uint16)
}

func (p *ownedSignInPresenter) OpenAuthorization(ctx context.Context, address string) error {
	if ctx == nil || ctx.Err() != nil || p == nil || p.origin == nil {
		return errors.New("authorization browser unavailable")
	}
	if err := openAuthorizationBrowser(p.origin, address); err != nil {
		return err
	}
	return ctx.Err()
}

func (p *ownedSignInPresenter) PresentCodes(ctx context.Context, start, confirm []byte) error {
	if ctx == nil || p == nil || len(start) == 0 || len(confirm) == 0 || len(start) > 16 || len(confirm) > 16 {
		return errors.New("authorization code display unavailable")
	}
	for _, sequence := range [][]byte{start, confirm} {
		for _, value := range sequence {
			if !(value >= '0' && value <= '9' || value >= 'A' && value <= 'Z') {
				return errors.New("authorization code display unavailable")
			}
		}
	}
	deadline, ok := ctx.Deadline()
	if !ok {
		return errors.New("authorization code display is unbounded")
	}
	remaining := time.Until(deadline)
	if remaining <= 0 {
		return context.DeadlineExceeded
	}
	millis := uint32(min(int64(remaining/time.Millisecond), int64((120*time.Second)/time.Millisecond)))
	if millis == 0 {
		return context.DeadlineExceeded
	}
	text := utf16.Encode([]rune("Open the authorization page in your browser and enter both one-time codes:\r\n\r\nStart: "))
	text = append(text, asciiUTF16(start)...)
	text = append(text, utf16.Encode([]rune("\r\nConfirm: "))...)
	text = append(text, asciiUTF16(confirm)...)
	text = append(text, 0)
	caption := append(utf16.Encode([]rune("Motchi device authorization")), 0)
	// The native call reads these buffers, so whoever runs it wipes them; a
	// presenter that gives up on a stalled dialog must not wipe them underneath it.
	show := p.messageBox
	if show == nil {
		show = messageBoxTimeout
	}
	wiped := p.wiped
	var buffersOwned atomic.Bool
	defer func() {
		if buffersOwned.CompareAndSwap(false, true) {
			wipeSignInBuffers(text, caption, wiped)
		}
	}()
	var dialogThread atomic.Uint32
	dialogDone := make(chan struct{})
	return runSignInCodeDialog(ctx, func() error {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		defer close(dialogDone)
		if !buffersOwned.CompareAndSwap(false, true) {
			return context.Canceled
		}
		defer wipeSignInBuffers(text, caption, wiped)
		if err := ctx.Err(); err != nil {
			return err
		}
		threadID, _, _ := syscall.NewLazyDLL("kernel32.dll").NewProc("GetCurrentThreadId").Call()
		dialogThread.Store(uint32(threadID))
		result, callErr := show(text, caption, millis)
		runtime.KeepAlive(text)
		runtime.KeepAlive(caption)
		if result == 0 || callErr == syscall.ERROR_PROC_NOT_FOUND {
			return errors.New("authorization code display unavailable")
		}
		if ctx.Err() != nil || result == 32000 {
			return context.DeadlineExceeded
		}
		return nil
	}, func() { dismissOwnedSignInDialog(&dialogThread, dialogDone) })
}

const signInDialogCancelBound = 2 * time.Second

func messageBoxTimeout(text, caption []uint16, millis uint32) (uintptr, error) {
	proc := syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxTimeoutW")
	result, _, callErr := proc.Call(0, uintptr(unsafe.Pointer(&text[0])), uintptr(unsafe.Pointer(&caption[0])),
		0x00000040|0x00040000, 0, uintptr(millis))
	return result, callErr
}

func wipeSignInBuffers(text, caption []uint16, wiped func(text, caption []uint16)) {
	wipeUTF16(text)
	wipeUTF16(caption)
	if wiped != nil {
		wiped(text, caption)
	}
}

func runSignInCodeDialog(ctx context.Context, show func() error, dismiss func()) error {
	if ctx == nil || show == nil {
		return errors.New("authorization code display unavailable")
	}
	if err := ctx.Err(); err != nil {
		return err
	}
	done := make(chan error, 1)
	go func() {
		done <- show()
	}()
	select {
	case err := <-done:
		return err
	case <-ctx.Done():
		if dismiss != nil {
			go dismiss()
		}
		timer := time.NewTimer(signInDialogCancelBound)
		defer timer.Stop()
		select {
		case <-done:
			return ctx.Err()
		case <-timer.C:
			return errors.New("authorization code dialog did not close promptly")
		}
	}
}

func dismissOwnedSignInDialog(threadID *atomic.Uint32, done <-chan struct{}) {
	for {
		if id := threadID.Load(); id != 0 && postCloseToOwnedDialog(id) {
			return
		}
		select {
		case <-done:
			return
		default:
			time.Sleep(5 * time.Millisecond)
		}
	}
}

// Go never frees callbacks and allows only a limited number of them, so the
// dismiss retry loop shares one. EnumThreadWindows is synchronous; the mutex
// guards the result of the single enumeration in flight.
var (
	dialogEnumMu       sync.Mutex
	dialogEnumPosted   bool
	dialogEnumCallback = sync.OnceValue(func() uintptr { return syscall.NewCallback(closeDialogWindow) })
)

func closeDialogWindow(hwnd, _ uintptr) uintptr {
	user32 := syscall.NewLazyDLL("user32.dll")
	var className [32]uint16
	n, _, _ := user32.NewProc("GetClassNameW").Call(hwnd, uintptr(unsafe.Pointer(&className[0])), uintptr(len(className)))
	if syscall.UTF16ToString(className[:n]) != "#32770" {
		return 1
	}
	result, _, _ := user32.NewProc("PostMessageW").Call(hwnd, 0x0010, 0, 0) // WM_CLOSE
	dialogEnumPosted = result != 0
	return 0
}

func postCloseToOwnedDialog(threadID uint32) bool {
	dialogEnumMu.Lock()
	defer dialogEnumMu.Unlock()
	dialogEnumPosted = false
	syscall.NewLazyDLL("user32.dll").NewProc("EnumThreadWindows").Call(uintptr(threadID), dialogEnumCallback(), 0)
	return dialogEnumPosted
}
func (p *ownedSignInPresenter) ClearCodes() {}

func asciiUTF16(value []byte) []uint16 {
	out := make([]uint16, len(value))
	for i, b := range value {
		out[i] = uint16(b)
	}
	return out
}

func wipeUTF16(value []uint16) {
	for i := range value {
		value[i] = 0
	}
}

var _ SignInPresenter = (*ownedSignInPresenter)(nil)
