//go:build windows

package provisioner

import (
	"context"
	"errors"
	"net/url"
	"runtime"
	"syscall"
	"time"
	"unicode/utf16"
	"unsafe"
)

type ownedSignInPresenter struct{ origin *url.URL }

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
	defer wipeUTF16(text)
	defer wipeUTF16(caption)
	proc := syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxTimeoutW")
	result, _, callErr := proc.Call(0, uintptr(unsafe.Pointer(&text[0])), uintptr(unsafe.Pointer(&caption[0])),
		0x00000040|0x00040000, 0, uintptr(millis))
	runtime.KeepAlive(text)
	runtime.KeepAlive(caption)
	if result == 0 || callErr == syscall.ERROR_PROC_NOT_FOUND {
		return errors.New("authorization code display unavailable")
	}
	if ctx.Err() != nil || result == 32000 {
		return context.DeadlineExceeded
	}
	return nil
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
