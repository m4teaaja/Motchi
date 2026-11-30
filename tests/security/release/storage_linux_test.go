package release_test

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"syscall"
	"testing"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

func TestLinuxStateRejectsSymlinksAndPublicDirectory(t *testing.T) {
	ctx := context.Background()
	s, _ := newStore(t)
	enroll(t, s)
	real := s.Path
	before := fixture(t, real)
	directoryLink := filepath.Join(t.TempDir(), "redirect")
	must(t, os.Symlink(filepath.Dir(real), directoryLink))
	s.Path = filepath.Join(directoryLink, filepath.Base(real))
	if _, err := s.Snapshot(ctx); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("redirected state directory accepted: %v", err)
	}
	alternate, _ := newStore(t)
	must(t, os.Mkdir(filepath.Dir(alternate.Path), 0755))
	if err := alternate.Enroll(ctx, policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("nonprivate directory accepted: %v", err)
	}
	must(t, os.Chmod(filepath.Dir(alternate.Path), 0700))
	must(t, os.Symlink(real, alternate.Path))
	if _, err := alternate.Snapshot(ctx); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("state symlink accepted: %v", err)
	}
	must(t, os.Remove(alternate.Path))
	must(t, syscall.Mkfifo(alternate.Path, 0600))
	if _, err := alternate.Snapshot(ctx); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("state FIFO accepted: %v", err)
	}
	s.Path = real
	unchanged(t, s, before)
}
