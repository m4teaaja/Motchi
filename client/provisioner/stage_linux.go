package provisioner

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"syscall"
)

func pinStageRoot(ctx context.Context, path string) (func(), error) {
	current := "/"
	for _, part := range strings.Split(strings.TrimPrefix(path, "/"), "/") {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		current = filepath.Join(current, part)
		if _, err := pinStageDir(current); err != nil {
			return nil, err
		}
	}
	return func() {}, nil
}

func pinStageRootResolved(ctx context.Context, path string) (string, func(), error) {
	release, err := pinStageRoot(ctx, path)
	if err != nil {
		return "", nil, err
	}
	return filepath.Clean(path), release, nil
}

func pinStageDir(path string) (func(), error) {
	info, err := os.Lstat(path)
	if err != nil {
		return nil, err
	}
	if !info.IsDir() {
		return nil, errors.New("invalid staging directory")
	}
	return func() {}, nil
}

func makeStageDir(path string) error { return os.Mkdir(path, 0700) }

// Linux supports portable fixtures. The owned startup profile is Windows.
func acquireLease(scope string, _ bool) (func() error, error) {
	dir, err := os.Open(scope)
	if err != nil {
		return nil, err
	}
	if err := syscall.Flock(int(dir.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		_ = dir.Close()
		if errors.Is(err, syscall.EWOULDBLOCK) {
			return nil, errLeaseHeld
		}
		return nil, err
	}
	return dir.Close, nil
}

func openStage(path string) (*os.File, error) {
	return os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_RDWR, 0600)
}

func checkStageFile(file *os.File) error {
	var st syscall.Stat_t
	if err := syscall.Fstat(int(file.Fd()), &st); err != nil {
		return err
	}
	if st.Nlink != 1 || st.Mode&syscall.S_IFMT != syscall.S_IFREG {
		return errors.New("invalid staging file identity")
	}
	return nil
}

func sealStageFile(file *os.File, _ string) (*os.File, error) { return file, nil }
