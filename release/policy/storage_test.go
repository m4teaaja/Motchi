package releasepolicy

import (
	"bytes"
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"
)

type fixtureClock struct{ now time.Time }

func (c fixtureClock) Now() time.Time { return c.now }

func TestInterruptedStatePublication(t *testing.T) {
	now := time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)
	s := Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: fixtureClock{now},
		ClockPolicy: ClockPolicy{Earliest: now.Add(-time.Hour), Latest: now.Add(time.Hour)}, Timeout: 15 * time.Second}
	root := MetadataIdentity{Version: 1, SHA256: Digest([]byte("root")), Length: 4}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	if err := s.Enroll(ctx, Test, root); err != nil {
		t.Fatal(err)
	}
	before, err := os.ReadFile(s.Path)
	if err != nil {
		t.Fatal(err)
	}
	command := exec.CommandContext(ctx, os.Args[0], "-test.run=^TestFixtureStateWriter$")
	command.Env = append(os.Environ(), "MOTCHI_TEST_INTERRUPTED_STATE="+s.Path)
	output, err := command.CombinedOutput()
	var exit *exec.ExitError
	if !errors.As(err, &exit) || exit.ExitCode() != 42 {
		t.Fatalf("writer did not exit after its flushed partial write: %v %s", err, output)
	}
	after, err := os.ReadFile(s.Path)
	if err != nil || !bytes.Equal(before, after) {
		t.Fatalf("partial write replaced committed bytes: %v", err)
	}
	if _, err := os.Stat(filepath.Join(filepath.Dir(s.Path), ".release-state-interrupted.tmp")); err != nil {
		t.Fatalf("partial write fixture missing: %v", err)
	}
	next := MetadataIdentity{Version: 2, SHA256: Digest([]byte("root2")), Length: 5}
	if err := s.RotateRoot(ctx, Test, root, next); err != nil {
		t.Fatalf("lock did not recover after process exit: %v", err)
	}
	st, err := s.Snapshot(ctx)
	if err != nil || st.Root != next {
		t.Fatalf("replacement did not persist the next root: %+v %v", st.Root, err)
	}
}

func TestFixtureStateWriter(t *testing.T) {
	path := os.Getenv("MOTCHI_TEST_INTERRUPTED_STATE")
	if path == "" {
		return
	}
	dir, err := openStateDirectory(context.Background(), filepath.Dir(path))
	if err != nil {
		t.Fatal(err)
	}
	lock, err := dir.tryLock(filepath.Base(path) + ".lock")
	if err != nil || lock == nil {
		t.Fatalf("fixture lock unavailable: %v", err)
	}
	tmp, err := dir.createTemp(".release-state-interrupted.tmp")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := tmp.WriteString(`{"schema":2,`); err != nil {
		t.Fatal(err)
	}
	if err := tmp.Sync(); err != nil {
		t.Fatal(err)
	}
	// Deliberately bypass cleanup, while still holding the lock and temp file.
	os.Exit(42)
}
