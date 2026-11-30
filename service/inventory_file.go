package service

import (
	"context"
	"io"
	"os"
)

// SelectReleaseFile selects one regular file for activation. Open fails if
// the path now identifies a different object, even if the bytes are equal.
// SignedInventory verifies the full payload and takes private custody.
func SelectReleaseFile(path string) (func(context.Context) (io.ReadCloser, error), error) {
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() {
		return nil, ErrUnavailable
	}
	initial, err := os.Open(path)
	if err != nil {
		return nil, ErrUnavailable
	}
	selected, statErr := initial.Stat()
	closeErr := initial.Close()
	if statErr != nil || closeErr != nil || !os.SameFile(info, selected) ||
		!selected.Mode().IsRegular() || selected.Size() < 1 || selected.Size() > maxTarget {
		return nil, ErrUnavailable
	}
	return func(ctx context.Context) (io.ReadCloser, error) {
		if ctx.Err() != nil {
			return nil, ErrUnavailable
		}
		f, err := os.Open(path)
		if err != nil {
			return nil, ErrUnavailable
		}
		actual, statErr := f.Stat()
		if statErr != nil || !actual.Mode().IsRegular() || !os.SameFile(selected, actual) || actual.Size() != selected.Size() {
			_ = f.Close()
			return nil, ErrUnavailable
		}
		return f, nil
	}, nil
}
