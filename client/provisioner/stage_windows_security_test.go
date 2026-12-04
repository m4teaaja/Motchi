//go:build windows

package provisioner

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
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

func TestWindowsStageRootResolvesDriveAliasBeforeStaging(t *testing.T) {
	target := filepath.Join(canonicalStageTestRoot(t), "alias-target")
	requireNTFS(t, target)
	if err := os.Mkdir(target, 0700); err != nil {
		t.Fatal(err)
	}
	var drive string
	for _, letter := range []string{"Z:", "Y:", "X:", "W:", "V:", "U:", "T:", "S:", "R:"} {
		if _, err := exec.Command("subst", letter, target).CombinedOutput(); err == nil {
			drive = letter
			t.Cleanup(func() { _ = exec.Command("subst", drive, "/d").Run() })
			break
		}
	}
	if drive == "" {
		t.Skip("no unused drive letter available for SUBST alias regression")
	}
	aliasedRoot := filepath.Join(drive+`\`, "stage-root")
	if err := os.Mkdir(aliasedRoot, 0700); err != nil {
		t.Fatal(err)
	}
	canonicalRoot := filepath.Join(target, "stage-root")
	if release, err := pinStageRoot(context.Background(), aliasedRoot); err == nil {
		release()
		t.Fatal("lexical alias unexpectedly passed the canonical path pin")
	}
	resolved, release, err := pinStageRootResolved(context.Background(), aliasedRoot)
	if err != nil {
		t.Fatalf("resolve and pin aliased staging root: %v", err)
	}
	defer release()
	if !strings.EqualFold(resolved, canonicalRoot) {
		t.Fatalf("resolved staging root=%q, want %q", resolved, canonicalRoot)
	}
	aliasInfo, err := os.Stat(aliasedRoot)
	if err != nil {
		t.Fatal(err)
	}
	resolvedInfo, err := os.Stat(resolved)
	if err != nil || !os.SameFile(aliasInfo, resolvedInfo) {
		t.Fatalf("resolved path did not preserve the aliased directory identity: info=%v err=%v", resolvedInfo, err)
	}
	stage, err := createStage(context.Background(), aliasedRoot, strings.Repeat("a", 64))
	if err != nil {
		t.Fatalf("create stage under aliased root: %v", err)
	}
	defer func() {
		if err := stage.close(); err != nil {
			t.Errorf("close stage under aliased root: %v", err)
		}
	}()
	if want := filepath.Join(canonicalRoot, strings.Repeat("a", 64)); !strings.EqualFold(stage.dir, want) {
		t.Fatalf("staging directory=%q, want canonical path %q", stage.dir, want)
	}
	if err := exec.Command("subst", drive, "/d").Run(); err != nil {
		t.Fatalf("remove drive alias while stage is pinned: %v", err)
	}
	if _, err := os.Stat(stage.path); err != nil {
		t.Fatalf("stage path depended on the removed alias: %v", err)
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
