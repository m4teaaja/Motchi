//go:build windows

package provisioner

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func TestUnpinnableAncestorIsRejectedWithoutPathFallback(t *testing.T) {
	root := filepath.Join(os.TempDir(), "Motchi-pin-test", "child")
	var reached []string
	release, err := pinStageRootUsing(context.Background(), root, func(path string) (func(), error) {
		reached = append(reached, path)
		if len(reached) == 2 {
			return nil, os.ErrPermission
		}
		return func() {}, nil
	})
	if err == nil || !errors.Is(err, os.ErrPermission) {
		t.Fatalf("unpinnable ancestor accepted: %v", err)
	}
	if release != nil {
		t.Fatal("rejected root returned live pins")
	}
	if len(reached) != 2 {
		t.Fatalf("continued pathname traversal after failed pin: %v", reached)
	}
}

func TestWindowsStageDirPinAllowsOverlappingGuards(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "pinned")
	if err := os.Mkdir(dir, 0700); err != nil {
		t.Fatal(err)
	}
	// The helper and the host must both be able to hold an equivalent
	// share-enforcing read guard on the same directory: the guard requests no
	// DELETE access, so a second guard cannot fail with a sharing violation.
	helper, err := pinStageDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	host, err := pinStageDir(dir)
	if err != nil {
		helper()
		t.Fatalf("host could not acquire an overlapping guard: %v", err)
	}
	// Rename/delete stays denied while either guard is held.
	if err := os.Rename(dir, dir+".moved"); err == nil {
		t.Fatal("pinned stage directory was renamed under overlapping guards")
	}
	if err := os.Remove(dir); err == nil {
		t.Fatal("pinned stage directory was deleted under overlapping guards")
	}
	host()
	helper()
	if err := os.Rename(dir, dir+".moved"); err != nil {
		t.Fatalf("unpinned directory could not be renamed: %v", err)
	}
	_ = os.Rename(dir+".moved", dir)
}

func TestWindowsStageDirPinDeniesRenameBeforeArtifactOpen(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "pinned")
	if err := os.Mkdir(dir, 0700); err != nil {
		t.Fatal(err)
	}
	release, err := pinStageDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	// No artifact file exists or is open yet. The share-enforcing directory
	// handle alone must deny rename/delete so a later pathname-based create or
	// cleanup cannot race an ancestor replacement.
	if err := os.Rename(dir, dir+".moved"); err == nil {
		t.Fatal("pinned stage directory was renamed before the artifact handle opened")
	}
	if err := os.Remove(dir); err == nil {
		t.Fatal("pinned stage directory was deleted before the artifact handle opened")
	}
	release()
	if err := os.Rename(dir, dir+".moved"); err != nil {
		t.Fatalf("unpinned directory could not be renamed: %v", err)
	}
	_ = os.Rename(dir+".moved", dir)
}
