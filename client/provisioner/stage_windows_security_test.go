//go:build windows

package provisioner

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"syscall"
	"testing"
	"unsafe"
)

// requireNTFS skips staging pin tests when the temp directory is not on a
// fixed NTFS volume: share-enforcing delete denial is an NTFS guarantee, and
// the production staging root already enforces the same volume requirement.
func requireNTFS(t *testing.T, path string) {
	t.Helper()
	volume := filepath.VolumeName(path) + `\`
	name, err := syscall.UTF16PtrFromString(volume)
	if err != nil {
		t.Skipf("cannot resolve volume name: %v", err)
	}
	kind, _, _ := driveType.Call(uintptr(unsafe.Pointer(name)))
	var fs [32]uint16
	ok, _, _ := volumeInfo.Call(uintptr(unsafe.Pointer(name)), 0, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(&fs[0])), uintptr(len(fs)))
	if kind != 3 || ok == 0 || syscall.UTF16ToString(fs[:]) != "NTFS" {
		t.Skip("staging pin tests require a fixed NTFS volume")
	}
}

// Test roots are owned by testing.T. Hosted Windows may expose its temporary
// directory through an alias, while pinStageDir requires a canonical path.
func canonicalStageTestRoot(t *testing.T) string {
	t.Helper()
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatalf("resolve isolated test directory: %v", err)
	}
	return root
}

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
	dir := filepath.Join(canonicalStageTestRoot(t), "pinned")
	requireNTFS(t, dir)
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
	dir := filepath.Join(canonicalStageTestRoot(t), "pinned")
	requireNTFS(t, dir)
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

func TestWindowsStageRootRejectsSubstAliasButAcceptsResolvedPath(t *testing.T) {
	root := canonicalStageTestRoot(t)
	requireNTFS(t, root)
	rootInfo, err := os.Stat(root)
	if err != nil {
		t.Fatalf("stat canonical staging root: %v", err)
	}

	var drive string
	for letter := 'D'; letter <= 'Z'; letter++ {
		candidate := string(letter) + ":"
		if _, err := os.Stat(candidate + `\`); errors.Is(err, os.ErrNotExist) {
			drive = candidate
			break
		}
	}
	if drive == "" {
		t.Skip("no unused drive letter available for SUBST alias test")
	}

	if output, err := exec.Command("subst", drive, filepath.Dir(root)).CombinedOutput(); err != nil {
		t.Fatalf("create owned SUBST alias: %v (%s)", err, output)
	}
	var cleanupMu sync.Mutex
	mapped := true
	unmap := func() {
		cleanupMu.Lock()
		defer cleanupMu.Unlock()
		if !mapped {
			return
		}
		if output, err := exec.Command("subst", "/d", drive).CombinedOutput(); err != nil {
			t.Errorf("remove owned SUBST alias: %v (%s)", err, output)
			return
		}
		if _, err := os.Stat(drive + `\`); !errors.Is(err, os.ErrNotExist) {
			t.Errorf("owned SUBST alias remained after removal: %v", err)
			return
		}
		mapped = false
	}
	t.Cleanup(unmap)

	// The alias points into the owned temp parent so both paths name the same
	// directory without making the staging root itself a volume root.
	aliasRoot := filepath.Join(drive+`\`, filepath.Base(root))
	aliasInfo, err := os.Stat(aliasRoot)
	if err != nil {
		t.Fatalf("stat SUBST alias: %v", err)
	}
	if !os.SameFile(rootInfo, aliasInfo) {
		t.Fatal("SUBST alias and canonical path do not identify the same directory")
	}
	if release, err := pinStageRoot(context.Background(), aliasRoot); err == nil {
		release()
		t.Fatal("strict staging pin accepted a SUBST alias path")
	}

	release, err := pinStageRoot(context.Background(), root)
	if err != nil {
		t.Fatalf("strict staging pin rejected the resolved owned path: %v", err)
	}
	release()
	unmap()
}

func TestWindowsSealedStageFileDeniesReplacementAndWrites(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "pinned")
	requireNTFS(t, dir)
	if err := os.Mkdir(dir, 0700); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "runtime.part")
	file, err := openStage(path)
	if err != nil {
		t.Fatal(err)
	}
	const payload = "authorized fixture bytes"
	if _, err := file.Write([]byte(payload)); err != nil {
		_ = file.Close()
		t.Fatal(err)
	}
	sealed, err := sealStageFile(file, path)
	if err != nil {
		t.Fatal(err)
	}
	defer sealed.Close()
	if err := os.Rename(path, path+".moved"); err == nil {
		t.Fatal("sealed runtime file was renamed")
	}
	if err := os.Remove(path); err == nil {
		t.Fatal("sealed runtime file was removed")
	}
	write, err := os.OpenFile(path, os.O_WRONLY, 0)
	if err == nil {
		_ = write.Close()
		t.Fatal("sealed runtime file was opened for writing")
	}
	data, err := os.ReadFile(path)
	if err != nil || string(data) != payload {
		t.Fatalf("sealed runtime read got %q, err=%v", data, err)
	}
	if err := sealed.Close(); err != nil {
		t.Fatal(err)
	}
	if err := os.Rename(path, path+".moved"); err != nil {
		t.Fatalf("file could not be renamed after its identity handle closed: %v", err)
	}
}
