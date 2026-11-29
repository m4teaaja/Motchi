package releasepolicy

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"
)

const (
	readControl      = 0x00020000
	openReparsePoint = 0x00200000
	backupSemantics  = 0x02000000
	reparsePoint     = 0x00000400
)

var (
	advapi          = syscall.NewLazyDLL("advapi32.dll")
	kernel          = syscall.NewLazyDLL("kernel32.dll")
	convertSDDL     = advapi.NewProc("ConvertStringSecurityDescriptorToSecurityDescriptorW")
	getSecurityInfo = advapi.NewProc("GetSecurityInfo")
	getSDControl    = advapi.NewProc("GetSecurityDescriptorControl")
	getACE          = advapi.NewProc("GetAce")
	getVolumeInfo   = kernel.NewProc("GetVolumeInformationW")
	getDriveType    = kernel.NewProc("GetDriveTypeW")
	moveFileEx      = kernel.NewProc("MoveFileExW")
	getFinalPath    = kernel.NewProc("GetFinalPathNameByHandleW")
)

type stateDirectory struct {
	path    string
	userSID string
	dirs    []syscall.Handle
}

func winPath(path string) *uint16 {
	// The caller has validated the drive and each path component.
	ptr, _ := syscall.UTF16PtrFromString(`\\?\` + path)
	return ptr
}

func openStateDirectory(ctx context.Context, path string) (*stateDirectory, error) {
	const driveFixed = 3
	volume := filepath.VolumeName(path)
	if len(volume) != 2 || volume[1] != ':' || strings.ContainsRune(path, 0) {
		return nil, ErrStateCorrupt
	}
	root := volume + `\`
	rootPtr, _ := syscall.UTF16PtrFromString(root)
	kind, _, _ := getDriveType.Call(uintptr(unsafe.Pointer(rootPtr)))
	var fsName [32]uint16
	ok, _, _ := getVolumeInfo.Call(uintptr(unsafe.Pointer(rootPtr)), 0, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(&fsName[0])), uintptr(len(fsName)))
	if kind != driveFixed || ok == 0 || syscall.UTF16ToString(fsName[:]) != "NTFS" {
		return nil, ErrStateCorrupt
	}
	user, err := currentSID()
	if err != nil {
		return nil, err
	}
	dir := &stateDirectory{path: path, userSID: user}
	parts := strings.Split(strings.TrimPrefix(path, root), `\`)
	current := root
	traverseOnly := false
	for i, part := range parts {
		if err := context.Cause(ctx); err != nil {
			dir.close()
			return nil, err
		}
		if part == "" || strings.ContainsAny(part, `:/*?"<>|`) || strings.HasSuffix(part, ".") || strings.HasSuffix(part, " ") {
			dir.close()
			return nil, ErrStateCorrupt
		}
		current = filepath.Join(current, part)
		last := i == len(parts)-1
		h, err := openWindowsDir(current, last)
		if last && errors.Is(err, syscall.ERROR_FILE_NOT_FOUND) {
			err = createPrivateDirectory(current, user)
			if err == nil || errors.Is(err, syscall.ERROR_ALREADY_EXISTS) {
				h, err = openWindowsDir(current, last)
			}
		}
		if !last && errors.Is(err, syscall.ERROR_ACCESS_DENIED) {
			// Some Windows ACLs permit traversal and attribute queries
			// without allowing a directory handle. Such ancestors remain
			// part of the trusted local placement prerequisite.
			attrs, attrErr := syscall.GetFileAttributes(winPath(current))
			if attrErr == nil && attrs&(syscall.FILE_ATTRIBUTE_DIRECTORY|reparsePoint) == syscall.FILE_ATTRIBUTE_DIRECTORY {
				traverseOnly = true
				continue
			}
		}
		if err != nil {
			dir.close()
			return nil, err
		}
		dir.dirs = append(dir.dirs, h)
		if last && (!privateACL(h, user, true) || traverseOnly && !matchesFinalPath(h, path)) {
			dir.close()
			return nil, ErrStateCorrupt
		}
	}
	return dir, nil
}

func matchesFinalPath(h syscall.Handle, path string) bool {
	var buffer [32768]uint16
	n, _, _ := getFinalPath.Call(uintptr(h), uintptr(unsafe.Pointer(&buffer[0])), uintptr(len(buffer)), 0)
	return n > 0 && n < uintptr(len(buffer)) &&
		strings.EqualFold(syscall.UTF16ToString(buffer[:n]), `\\?\`+path)
}

func openWindowsDir(path string, private bool) (syscall.Handle, error) {
	var access uint32
	if private {
		access |= readControl
	}
	// Keep each component open without delete sharing until the transaction ends.
	h, err := syscall.CreateFile(winPath(path), access, syscall.FILE_SHARE_READ|syscall.FILE_SHARE_WRITE,
		nil, syscall.OPEN_EXISTING, backupSemantics|openReparsePoint, 0)
	if err != nil {
		return 0, err
	}
	var info syscall.ByHandleFileInformation
	if syscall.GetFileInformationByHandle(h, &info) != nil ||
		info.FileAttributes&(syscall.FILE_ATTRIBUTE_DIRECTORY|reparsePoint) != syscall.FILE_ATTRIBUTE_DIRECTORY {
		syscall.CloseHandle(h)
		return 0, ErrStateCorrupt
	}
	return h, nil
}

func currentSID() (string, error) {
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

func createPrivateDirectory(path, user string) error {
	sddl, _ := syscall.UTF16PtrFromString("O:" + user + "D:P(A;OICI;FA;;;" + user + ")(A;OICI;FA;;;SY)")
	var sd uintptr
	ok, _, err := convertSDDL.Call(uintptr(unsafe.Pointer(sddl)), 1, uintptr(unsafe.Pointer(&sd)), 0)
	if ok == 0 {
		return err
	}
	defer syscall.LocalFree(syscall.Handle(sd))
	sa := syscall.SecurityAttributes{Length: uint32(unsafe.Sizeof(syscall.SecurityAttributes{})), SecurityDescriptor: sd}
	return syscall.CreateDirectory(winPath(path), &sa)
}

func privateACL(h syscall.Handle, user string, protected bool) bool {
	const (
		fileObject    = 1
		ownerAndDACL  = 5
		daclProtected = 0x1000
		adminSID      = "S-1-5-32-544"
		systemSID     = "S-1-5-18"
	)
	var owner *syscall.SID
	var acl *struct {
		revision, reserved        byte
		size, aceCount, reserved2 uint16
	}
	var sd uintptr
	status, _, _ := getSecurityInfo.Call(uintptr(h), fileObject, ownerAndDACL,
		uintptr(unsafe.Pointer(&owner)), 0, uintptr(unsafe.Pointer(&acl)), 0, uintptr(unsafe.Pointer(&sd)))
	if status != 0 {
		return false
	}
	defer syscall.LocalFree(syscall.Handle(sd))
	if owner == nil || acl == nil {
		return false
	}
	ownerSID, err := owner.String()
	if err != nil || (ownerSID != user && ownerSID != systemSID && ownerSID != adminSID) {
		return false
	}
	if protected {
		var control uint16
		var revision uint32
		ok, _, _ := getSDControl.Call(sd, uintptr(unsafe.Pointer(&control)), uintptr(unsafe.Pointer(&revision)))
		if ok == 0 || control&daclProtected == 0 {
			return false
		}
	}
	for i := uint16(0); i < acl.aceCount; i++ {
		var ace *struct {
			kind, flags byte
			size        uint16
			mask        uint32
			sid         syscall.SID
		}
		ok, _, _ := getACE.Call(uintptr(unsafe.Pointer(acl)), uintptr(i), uintptr(unsafe.Pointer(&ace)))
		if ok == 0 || ace == nil || ace.size < 16 {
			return false
		}
		switch ace.kind {
		case 0: // ACCESS_ALLOWED_ACE
			sid, err := ace.sid.String()
			if err != nil || (sid != user && sid != systemSID && sid != adminSID) {
				return false
			}
		case 1: // ACCESS_DENIED_ACE
		default:
			return false
		}
	}
	return true
}

func (d *stateDirectory) close() {
	for i := len(d.dirs) - 1; i >= 0; i-- {
		syscall.CloseHandle(d.dirs[i])
	}
}

func (d *stateDirectory) openRegular(name string, access, create uint32) (*os.File, error) {
	h, err := syscall.CreateFile(winPath(filepath.Join(d.path, name)), access|readControl, 0, nil, create, openReparsePoint, 0)
	if err != nil {
		return nil, err
	}
	var info syscall.ByHandleFileInformation
	kind, err := syscall.GetFileType(h)
	if err != nil || kind != syscall.FILE_TYPE_DISK || syscall.GetFileInformationByHandle(h, &info) != nil ||
		info.FileAttributes&(syscall.FILE_ATTRIBUTE_DIRECTORY|reparsePoint) != 0 ||
		info.NumberOfLinks != 1 || !privateACL(h, d.userSID, false) {
		syscall.CloseHandle(h)
		return nil, ErrStateCorrupt
	}
	return os.NewFile(uintptr(h), name), nil
}

func (d *stateDirectory) tryLock(name string) (*os.File, error) {
	const sharingViolation = syscall.Errno(32)
	f, err := d.openRegular(name, syscall.GENERIC_READ|syscall.GENERIC_WRITE, syscall.OPEN_ALWAYS)
	if errors.Is(err, sharingViolation) {
		return nil, nil
	}
	return f, err
}

func (d *stateDirectory) openRead(name string) (*os.File, error) {
	return d.openRegular(name, syscall.GENERIC_READ, syscall.OPEN_EXISTING)
}

func (d *stateDirectory) createTemp(name string) (*os.File, error) {
	return d.openRegular(name, syscall.GENERIC_WRITE, syscall.CREATE_NEW)
}

func (d *stateDirectory) remove(name string) {
	syscall.DeleteFile(winPath(filepath.Join(d.path, name)))
}

func (d *stateDirectory) replace(temp, name string) error {
	const replaceExistingAndWriteThrough = 0x1 | 0x8
	src, dst := winPath(filepath.Join(d.path, temp)), winPath(filepath.Join(d.path, name))
	ok, _, _ := moveFileEx.Call(uintptr(unsafe.Pointer(src)), uintptr(unsafe.Pointer(dst)), replaceExistingAndWriteThrough)
	if ok == 0 {
		// The OS may have completed the rename before a write-through failure.
		return ErrStateDurability
	}
	return nil
}
