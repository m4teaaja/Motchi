//go:build windows

package provisioner

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"testing"
	"unsafe"
)

const (
	dosDeviceRawTargetPath      = 0x00000001
	dosDeviceRemoveDefinition   = 0x00000002
	dosDeviceExactMatchOnRemove = 0x00000004
	dosDeviceBufferSize         = 32768
)

var (
	queryDosDeviceProc  = syscall.NewLazyDLL("kernel32.dll").NewProc("QueryDosDeviceW")
	defineDosDeviceProc = syscall.NewLazyDLL("kernel32.dll").NewProc("DefineDosDeviceW")
)

func queryDosDeviceTargets(device string) ([]string, error) {
	name, err := syscall.UTF16PtrFromString(device)
	if err != nil {
		return nil, err
	}
	buffer := make([]uint16, dosDeviceBufferSize)
	n, _, callErr := queryDosDeviceProc.Call(uintptr(unsafe.Pointer(name)), uintptr(unsafe.Pointer(&buffer[0])), uintptr(len(buffer)))
	if n == 0 {
		return nil, callErr
	}

	targets := make([]string, 0, 1)
	for start := 0; start < int(n); {
		end := start
		for end < int(n) && buffer[end] != 0 {
			end++
		}
		if end == start {
			break
		}
		targets = append(targets, syscall.UTF16ToString(buffer[start:end]))
		start = end + 1
	}
	return targets, nil
}

func defineDosDevice(device, target string) error {
	name, err := syscall.UTF16PtrFromString(device)
	if err != nil {
		return err
	}
	path, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return err
	}
	if ok, _, callErr := defineDosDeviceProc.Call(dosDeviceRawTargetPath, uintptr(unsafe.Pointer(name)), uintptr(unsafe.Pointer(path))); ok == 0 {
		return callErr
	}
	return nil
}

func removeDosDeviceExact(device, target string) error {
	name, err := syscall.UTF16PtrFromString(device)
	if err != nil {
		return err
	}
	path, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return err
	}
	flags := uintptr(dosDeviceRemoveDefinition | dosDeviceExactMatchOnRemove | dosDeviceRawTargetPath)
	if ok, _, callErr := defineDosDeviceProc.Call(flags, uintptr(unsafe.Pointer(name)), uintptr(unsafe.Pointer(path))); ok == 0 {
		return callErr
	}
	return nil
}

func dosDeviceAbsent(err error) bool {
	return errors.Is(err, syscall.ERROR_FILE_NOT_FOUND)
}

func hasDosDeviceTarget(target string, targets []string) bool {
	for _, candidate := range targets {
		if strings.EqualFold(candidate, target) {
			return true
		}
	}
	return false
}

func currentDosDeviceTargetIs(target string, targets []string) bool {
	return len(targets) > 0 && strings.EqualFold(targets[0], target)
}

// removeOwnedDosDevice is safe to call again after the drive name is reused:
// it removes only the target this test created, and the OS exact-match flag
// closes the race between the namespace query and removal.
func removeOwnedDosDevice(device, target string, query func(string) ([]string, error), removeExact func(string, string) error) error {
	targets, err := query(device)
	if dosDeviceAbsent(err) {
		return nil
	}
	if err != nil {
		return err
	}
	if !hasDosDeviceTarget(target, targets) {
		return nil
	}
	if err := removeExact(device, target); err != nil {
		current, queryErr := query(device)
		if dosDeviceAbsent(queryErr) || (queryErr == nil && !hasDosDeviceTarget(target, current)) {
			return nil
		}
		if queryErr != nil {
			return errors.Join(err, queryErr)
		}
		return err
	}
	current, err := query(device)
	if dosDeviceAbsent(err) || (err == nil && !hasDosDeviceTarget(target, current)) {
		return nil
	}
	if err != nil {
		return err
	}
	return errors.New("owned DOS-device target remained after exact removal")
}

func TestRemoveOwnedDosDevicePreservesReusedLetter(t *testing.T) {
	const (
		device   = "Q:"
		owned    = `\??\C:\owned\parent`
		replaced = `\??\C:\replacement`
	)
	current := []string{owned}
	removeCalls := 0
	query := func(string) ([]string, error) { return append([]string(nil), current...), nil }
	removeExact := func(_, target string) error {
		removeCalls++
		if !hasDosDeviceTarget(target, current) {
			return syscall.ERROR_FILE_NOT_FOUND
		}
		current = nil
		return nil
	}

	if err := removeOwnedDosDevice(device, owned, query, removeExact); err != nil {
		t.Fatalf("remove owned mapping: %v", err)
	}
	current = []string{replaced}
	if err := removeOwnedDosDevice(device, owned, query, removeExact); err != nil {
		t.Fatalf("repeat cleanup after drive-letter reuse: %v", err)
	}
	if removeCalls != 1 || len(current) != 1 || current[0] != replaced {
		t.Fatalf("replacement mapping was not preserved: remove calls=%d targets=%v", removeCalls, current)
	}
}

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
		_, err := queryDosDeviceTargets(candidate)
		if dosDeviceAbsent(err) {
			drive = candidate
			break
		}
		if err != nil {
			t.Fatalf("query DOS-device namespace for %s: %v", candidate, err)
		}
	}
	if drive == "" {
		t.Skip("no unused drive letter available for SUBST alias test")
	}

	target := `\??\` + filepath.Dir(root)
	if err := defineDosDevice(drive, target); err != nil {
		t.Fatalf("create owned DOS-device alias: %v", err)
	}
	var cleanupMu sync.Mutex
	unmap := func() {
		cleanupMu.Lock()
		defer cleanupMu.Unlock()
		if err := removeOwnedDosDevice(drive, target, queryDosDeviceTargets, removeDosDeviceExact); err != nil {
			t.Errorf("remove owned DOS-device alias: %v", err)
		}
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
	assertOwnedAlias := func() {
		t.Helper()
		targets, err := queryDosDeviceTargets(drive)
		if err != nil || !currentDosDeviceTargetIs(target, targets) {
			t.Fatalf("owned DOS-device alias changed unexpectedly: targets=%v err=%v", targets, err)
		}
	}
	assertOwnedAlias()
	if release, err := pinStageRoot(context.Background(), aliasRoot); err == nil {
		release()
		t.Fatal("strict staging pin accepted a SUBST alias path")
	} else if !strings.Contains(err.Error(), "staging directory resolved unexpectedly") {
		t.Fatalf("SUBST alias rejected for unexpected reason: %v", err)
	}
	assertOwnedAlias()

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
