package provisioner

import (
	"context"
	"crypto/sha256"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"
)

const (
	openReparsePoint = 0x00200000
	reparsePoint     = 0x00000400
	backupSemantics  = 0x02000000
	readAttributes   = 0x00000080
	listDirectory    = 0x00000001 // FILE_LIST_DIRECTORY
)

var (
	kernel              = syscall.NewLazyDLL("kernel32.dll")
	createEvent         = kernel.NewProc("CreateEventW")
	localFree           = kernel.NewProc("LocalFree")
	convertSDDL         = syscall.NewLazyDLL("advapi32.dll").NewProc("ConvertStringSecurityDescriptorToSecurityDescriptorW")
	finalPath           = kernel.NewProc("GetFinalPathNameByHandleW")
	driveType           = kernel.NewProc("GetDriveTypeW")
	volumeInfo          = kernel.NewProc("GetVolumeInformationW")
	waitForSingleObject = kernel.NewProc("WaitForSingleObject")
)

// True only when the fixed native supervisor supplied its inherited
// per-profile event handle on stderr. The native process owns the event until
// both helper and runtime have retired.
var inheritedProfileLease bool

func adoptInheritedProfileLease(handle uintptr) bool {
	if handle == 0 {
		return false
	}
	result, _, _ := waitForSingleObject.Call(handle, 0)
	if result != 258 { // WAIT_TIMEOUT: a valid, unsignaled event is still owned.
		return false
	}
	inheritedProfileLease = true
	return true
}

func userSID() (string, error) {
	token, err := syscall.OpenCurrentProcessToken()
	if err != nil {
		return "", err
	}
	defer token.Close()
	user, err := token.GetTokenUser()
	if err != nil {
		return "", err
	}
	return user.User.Sid.String()
}

// A process-independent object provides the lease without binding ownership
// to a Go thread. Global scope covers multiple sessions for the same SID.
func acquireLease(root string, fixture bool) (func() error, error) {
	if inheritedProfileLease {
		return func() error { return nil }, nil
	}
	scope, err := userSID()
	if err != nil {
		return nil, err
	}
	if fixture {
		scope += fmt.Sprintf(".Fixture.%x", sha256.Sum256([]byte(strings.ToLower(root))))
	}
	name, err := syscall.UTF16PtrFromString("Global\\Motchi.Standalone.Profile1." + scope)
	if err != nil {
		return nil, err
	}
	h, _, callErr := createEvent.Call(0, 0, 0, uintptr(unsafe.Pointer(name)))
	if h == 0 {
		return nil, callErr
	}
	if errors.Is(callErr, syscall.ERROR_ALREADY_EXISTS) {
		_ = syscall.CloseHandle(syscall.Handle(h))
		return nil, errLeaseHeld
	}
	return func() error { return syscall.CloseHandle(syscall.Handle(h)) }, nil
}

func pinStageRoot(ctx context.Context, path string) (func(), error) {
	return pinStageRootUsing(ctx, path, pinStageDir)
}

// pinStageRootResolved binds an aliased drive or directory name to the
// canonical local path reported by the pinned directory handle. It keeps the
// original ancestor guards while it pins the canonical chain, then compares
// the root file identity before returning a path that remains stable if the
// alias itself changes.
func pinStageRootResolved(ctx context.Context, path string) (string, func(), error) {
	volume := filepath.VolumeName(path)
	if len(volume) != 2 || volume[1] != ':' || strings.ContainsAny(path[2:], `:/`) {
		return "", nil, errors.New("staging requires an absolute local drive path")
	}
	if err := requireFixedNTFS(volume); err != nil {
		return "", nil, err
	}
	parts := strings.Split(path[3:], `\`)
	current := volume + `\`
	var pins []func()
	unpinOriginal := func() {
		for i := len(pins) - 1; i >= 0; i-- {
			pins[i]()
		}
	}
	for i, part := range parts {
		if err := ctx.Err(); err != nil {
			unpinOriginal()
			return "", nil, err
		}
		if part == "" || strings.HasSuffix(part, ".") || strings.HasSuffix(part, " ") {
			unpinOriginal()
			return "", nil, errors.New("invalid staging ancestor")
		}
		current = filepath.Join(current, part)
		release, resolved, identity, err := pinStageDirResolved(current)
		if err != nil {
			unpinOriginal()
			return "", nil, fmt.Errorf("ancestor %d of %d: %w", i+1, len(parts), err)
		}
		pins = append(pins, release)
		if i == len(parts)-1 {
			if !strings.HasPrefix(strings.ToLower(resolved), strings.ToLower(`\\?\`)) {
				unpinOriginal()
				return "", nil, errors.New("staging root resolved outside a local drive path")
			}
			canonical := strings.TrimPrefix(resolved, `\\?\`)
			if len(canonical) < 3 || len(filepath.VolumeName(canonical)) != 2 || canonical[1] != ':' || strings.ContainsAny(canonical[2:], `:/`) {
				unpinOriginal()
				return "", nil, errors.New("staging root resolved outside a local drive path")
			}
			if err := requireFixedNTFS(filepath.VolumeName(canonical)); err != nil {
				unpinOriginal()
				return "", nil, err
			}
			canonicalRelease, err := pinStageRoot(ctx, canonical)
			if err != nil {
				unpinOriginal()
				return "", nil, fmt.Errorf("pin canonical staging root: %w", err)
			}
			rootRelease, canonicalPath, canonicalIdentity, err := pinStageDirResolved(canonical)
			if err != nil || !strings.EqualFold(canonicalPath, resolved) || canonicalIdentity != identity {
				canonicalRelease()
				if rootRelease != nil {
					rootRelease()
				}
				unpinOriginal()
				if err != nil {
					return "", nil, fmt.Errorf("recheck canonical staging root: %w", err)
				}
				return "", nil, errors.New("staging root identity changed while resolving alias")
			}
			return canonical, func() {
				rootRelease()
				canonicalRelease()
				unpinOriginal()
			}, nil
		}
	}
	unpinOriginal()
	return "", nil, errors.New("invalid staging root")
}

func requireFixedNTFS(volume string) error {
	name, err := syscall.UTF16PtrFromString(volume + `\`)
	if err != nil {
		return err
	}
	kind, _, _ := driveType.Call(uintptr(unsafe.Pointer(name)))
	var filesystem [32]uint16
	ok, _, _ := volumeInfo.Call(uintptr(unsafe.Pointer(name)), 0, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(&filesystem[0])), uintptr(len(filesystem)))
	if kind != 3 || ok == 0 || syscall.UTF16ToString(filesystem[:]) != "NTFS" {
		return errors.New("staging requires a fixed NTFS volume")
	}
	return nil
}

type stageDirectoryIdentity struct {
	volume, indexHigh, indexLow uint32
}

// pinStageDirResolved opens a no-reparse directory with read sharing and no
// delete sharing. FILE_LIST_DIRECTORY is the share-enforcing read right; a
// metadata-only handle would not stop a parent from being renamed while the
// helper believes it is pinned. The returned final path and identity let the
// root boundary normalize an alias without weakening the guard.
func pinStageDirResolved(path string) (func(), string, stageDirectoryIdentity, error) {
	name, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return nil, "", stageDirectoryIdentity{}, err
	}
	h, err := syscall.CreateFile(name, listDirectory|readAttributes, syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE,
		nil, syscall.OPEN_EXISTING, backupSemantics|openReparsePoint, 0)
	if err != nil {
		return nil, "", stageDirectoryIdentity{}, err
	}
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(h, &info); err != nil ||
		info.FileAttributes&(syscall.FILE_ATTRIBUTE_DIRECTORY|reparsePoint) != syscall.FILE_ATTRIBUTE_DIRECTORY {
		_ = syscall.CloseHandle(h)
		return nil, "", stageDirectoryIdentity{}, errors.New("invalid staging directory identity")
	}
	var resolved [32768]uint16
	n, _, _ := finalPath.Call(uintptr(h), uintptr(unsafe.Pointer(&resolved[0])), uintptr(len(resolved)), 0)
	if n == 0 || n >= uintptr(len(resolved)) {
		_ = syscall.CloseHandle(h)
		return nil, "", stageDirectoryIdentity{}, errors.New("staging directory resolved unexpectedly")
	}
	return func() { _ = syscall.CloseHandle(h) }, syscall.UTF16ToString(resolved[:n]),
		stageDirectoryIdentity{info.VolumeSerialNumber, info.FileIndexHigh, info.FileIndexLow}, nil
}

func pinStageRootUsing(ctx context.Context, path string, pinDirectory func(string) (func(), error)) (func(), error) {
	volume := filepath.VolumeName(path)
	if len(volume) != 2 || volume[1] != ':' || strings.ContainsAny(path[2:], `:/`) {
		return nil, errors.New("staging requires an absolute local drive path")
	}
	var pins []func()
	unpin := func() {
		for i := len(pins) - 1; i >= 0; i-- {
			pins[i]()
		}
	}
	current := volume + `\`
	if err := requireFixedNTFS(volume); err != nil {
		return nil, err
	}
	parts := strings.Split(path[3:], `\`)
	for i, part := range parts {
		if err := ctx.Err(); err != nil {
			unpin()
			return nil, err
		}
		if part == "" || strings.HasSuffix(part, ".") || strings.HasSuffix(part, " ") {
			unpin()
			return nil, errors.New("invalid staging ancestor")
		}
		current = filepath.Join(current, part)
		release, err := pinDirectory(current)
		if err != nil {
			unpin()
			return nil, fmt.Errorf("ancestor %d of %d: %w", i+1, len(parts), err)
		}
		pins = append(pins, release)
	}
	return unpin, nil
}

func pinStageDir(path string) (func(), error) {
	release, resolved, _, err := pinStageDirResolved(path)
	if err != nil {
		return nil, err
	}
	if !strings.EqualFold(resolved, `\\?\`+path) {
		release()
		return nil, errors.New("staging directory resolved unexpectedly")
	}
	return release, nil
}

func makeStageDir(path string) error {
	sid, err := userSID()
	if err != nil {
		return err
	}
	sddl, err := syscall.UTF16PtrFromString("O:" + sid + "D:P(A;OICI;FA;;;" + sid + ")(A;OICI;FA;;;SY)")
	if err != nil {
		return err
	}
	var descriptor uintptr
	ok, _, callErr := convertSDDL.Call(uintptr(unsafe.Pointer(sddl)), 1, uintptr(unsafe.Pointer(&descriptor)), 0)
	if ok == 0 {
		return callErr
	}
	defer localFree.Call(descriptor)
	attrs := syscall.SecurityAttributes{Length: uint32(unsafe.Sizeof(syscall.SecurityAttributes{})), SecurityDescriptor: descriptor}
	name, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return err
	}
	return syscall.CreateDirectory(name, &attrs)
}

func openStage(path string) (*os.File, error) {
	if len(filepath.VolumeName(path)) != 2 {
		return nil, errors.New("staging requires a drive path")
	}
	name, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return nil, err
	}
	h, err := syscall.CreateFile(name, syscall.GENERIC_READ|syscall.GENERIC_WRITE,
		syscall.FILE_SHARE_READ, nil, syscall.CREATE_NEW, openReparsePoint|syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return nil, err
	}
	file := os.NewFile(uintptr(h), path)
	return file, checkStageFile(file)
}

func openStageReadOnly(path string) (*os.File, error) {
	if len(filepath.VolumeName(path)) != 2 {
		return nil, errors.New("staging requires a drive path")
	}
	name, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return nil, err
	}
	h, err := syscall.CreateFile(name, syscall.GENERIC_READ|readAttributes, syscall.FILE_SHARE_READ,
		nil, syscall.OPEN_EXISTING, openReparsePoint|syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return nil, err
	}
	file := os.NewFile(uintptr(h), path)
	if err := checkStageFile(file); err != nil {
		_ = file.Close()
		return nil, err
	}
	return file, nil
}

func stageFileIdentity(file *os.File) (uint32, uint32, uint32, uint64, error) {
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(syscall.Handle(file.Fd()), &info); err != nil {
		return 0, 0, 0, 0, err
	}
	size := uint64(info.FileSizeHigh)<<32 | uint64(info.FileSizeLow)
	return info.VolumeSerialNumber, info.FileIndexHigh, info.FileIndexLow, size, nil
}

func sealStageFile(file *os.File, path string) (*os.File, error) {
	volume, indexHigh, indexLow, size, err := stageFileIdentity(file)
	if err != nil {
		return nil, err
	}
	if err = file.Close(); err != nil {
		return nil, err
	}
	sealed, err := openStageReadOnly(path)
	if err != nil {
		return nil, err
	}
	sealedVolume, sealedIndexHigh, sealedIndexLow, sealedSize, err := stageFileIdentity(sealed)
	if err != nil || sealedVolume != volume || sealedIndexHigh != indexHigh || sealedIndexLow != indexLow || sealedSize != size {
		_ = sealed.Close()
		if err != nil {
			return nil, err
		}
		return nil, errors.New("staging file identity changed while sealing")
	}
	return sealed, nil
}

func checkStageFile(file *os.File) error {
	var info syscall.ByHandleFileInformation
	err := syscall.GetFileInformationByHandle(syscall.Handle(file.Fd()), &info)
	if err != nil || info.NumberOfLinks != 1 || info.FileAttributes&(reparsePoint|syscall.FILE_ATTRIBUTE_DIRECTORY) != 0 {
		return errors.New("invalid staging file identity")
	}
	return nil
}
