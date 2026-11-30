package release_test

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"testing"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

func TestWindowsStateRejectsJunctionAndUnprotectedDirectory(t *testing.T) {
	ctx := context.Background()
	s, _ := newStore(t)
	enroll(t, s)
	before := fixture(t, s.Path)
	junction := filepath.Join(t.TempDir(), "redirect")
	cmd := exec.Command("cmd.exe", "/d", "/c", "mklink", "/J", junction, filepath.Dir(s.Path))
	if b, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("create disposable junction: %v %s", err, b)
	}
	t.Cleanup(func() { os.Remove(junction) })
	redirected := s
	redirected.Path = filepath.Join(junction, filepath.Base(s.Path))
	if _, err := redirected.Snapshot(ctx); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("redirected state directory accepted: %v", err)
	}
	if err := redirected.Enroll(ctx, policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("redirected enrollment was not rejected at the path boundary: %v", err)
	}
	unchanged(t, s, before)

	alternate, _ := newStore(t)
	must(t, os.Mkdir(filepath.Dir(alternate.Path), 0700))
	if err := alternate.Enroll(ctx, policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("unprotected inherited DACL accepted: %v", err)
	}
}
