package releasepolicy

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"
)

const maxStateBytes = 64 * 1024

var (
	ErrStateTimeout    = errors.New("release state transaction timed out")
	ErrStateDurability = errors.New("release state publication durability uncertain")
	stateName          = regexp.MustCompile(`^[a-zA-Z0-9_-][a-zA-Z0-9._-]{0,95}$`)
)

func (s Store) withLock(ctx context.Context, fn func(context.Context, *stateDirectory, string) error) error {
	if err := context.Cause(ctx); err != nil {
		return err
	}
	if s.Clock == nil || !s.ClockPolicy.Valid() {
		return ErrClock
	}
	dirName, name := filepath.Split(s.Path)
	dirName = filepath.Clean(dirName)
	if !filepath.IsAbs(s.Path) || filepath.Clean(s.Path) != s.Path || !stateName.MatchString(name) ||
		strings.HasSuffix(name, ".") || dirName == filepath.VolumeName(dirName)+string(filepath.Separator) {
		return ErrInvalid
	}
	timeout := s.Timeout
	if timeout <= 0 {
		timeout = 2 * time.Second
	}
	ctx, cancel := context.WithTimeoutCause(ctx, timeout, ErrStateTimeout)
	defer cancel()

	dir, err := openStateDirectory(ctx, dirName)
	if err != nil {
		if canceled := context.Cause(ctx); canceled != nil {
			return canceled
		}
		return ErrStateCorrupt
	}
	defer dir.close()
	for {
		if err := context.Cause(ctx); err != nil {
			return err
		}
		lock, err := dir.tryLock(name + ".lock")
		if err != nil {
			return ErrStateCorrupt
		}
		if lock != nil {
			defer lock.Close()
			if err := context.Cause(ctx); err != nil {
				return err
			}
			return fn(ctx, dir, name)
		}
		timer := time.NewTimer(5 * time.Millisecond)
		select {
		case <-ctx.Done():
			timer.Stop()
			return context.Cause(ctx)
		case <-timer.C:
		}
	}
}

func readState(ctx context.Context, dir *stateDirectory, name string, clock ClockPolicy) (State, error) {
	var st State
	if err := context.Cause(ctx); err != nil {
		return st, err
	}
	f, err := dir.openRead(name)
	if errors.Is(err, os.ErrNotExist) {
		return st, ErrStateMissing
	}
	if err != nil {
		return st, ErrStateCorrupt
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || info.Size() < 1 || info.Size() > maxStateBytes {
		return st, ErrStateCorrupt
	}
	b, err := io.ReadAll(io.LimitReader(f, maxStateBytes+1))
	if err != nil || int64(len(b)) != info.Size() {
		return State{}, ErrStateCorrupt
	}
	if !decodeStrict(b, &st, 7) {
		var legacy legacyState
		if !decodeStrict(b, &legacy, 5) {
			return State{}, ErrStateCorrupt
		}
		var ok bool
		st, ok = legacy.upgrade(clock)
		if !ok {
			return State{}, ErrStateCorrupt
		}
	} else if !st.valid(clock) {
		return State{}, ErrStateCorrupt
	}
	if err := context.Cause(ctx); err != nil {
		return State{}, err
	}
	return st, nil
}

func writeState(ctx context.Context, dir *stateDirectory, name string, st State, check func() error) error {
	if err := context.Cause(ctx); err != nil {
		return err
	}
	b, err := json.Marshal(st)
	if err != nil || len(b) > maxStateBytes {
		return ErrStateCorrupt
	}
	var nonce [16]byte
	rand.Read(nonce[:])
	temp := ".release-state-" + hex.EncodeToString(nonce[:]) + ".tmp"
	f, err := dir.createTemp(temp)
	if err != nil {
		return ErrStateCorrupt
	}
	defer dir.remove(temp)
	_, err = f.Write(b)
	if err == nil {
		err = f.Sync()
	}
	closeErr := f.Close()
	if err != nil || closeErr != nil {
		return ErrStateCorrupt
	}
	if err := context.Cause(ctx); err != nil {
		return err
	}
	if err := check(); err != nil {
		return err
	}
	if err := context.Cause(ctx); err != nil {
		return err
	}
	// Atomic replacement is the commit boundary. Once entered, finish
	// publication and durability even if the caller cancels during the call.
	return dir.replace(temp, name)
}
