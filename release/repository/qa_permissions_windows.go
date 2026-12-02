//go:build windows

package repository

import (
	"fmt"
	"os"
	"path/filepath"
	"unsafe"

	"golang.org/x/sys/windows"
)

const qaOwnerFileAccess = windows.ACCESS_MASK(0x001F01FF)

func secureQADirectory(directory string) error {
	token, err := windows.OpenCurrentProcessToken()
	if err != nil {
		return err
	}
	defer token.Close()
	user, err := token.GetTokenUser()
	if err != nil {
		return fmt.Errorf("read current Windows token: %w", err)
	}
	if user == nil || user.User.Sid == nil {
		return fmt.Errorf("current Windows token has no user SID: %w", ErrInvalid)
	}
	entries, err := os.ReadDir(directory)
	if err != nil {
		return err
	}
	if err = setOwnerOnlyACL(directory, user.User.Sid, true); err != nil {
		return err
	}
	for _, entry := range entries {
		path := filepath.Join(directory, entry.Name())
		info, statErr := os.Lstat(path)
		if statErr != nil || !info.Mode().IsRegular() {
			return ErrInvalid
		}
		if err = setOwnerOnlyACL(path, user.User.Sid, false); err != nil {
			return err
		}
	}
	return nil
}

func setOwnerOnlyACL(path string, sid *windows.SID, inherit bool) error {
	flags := uint32(windows.NO_INHERITANCE)
	if inherit {
		flags = windows.SUB_CONTAINERS_AND_OBJECTS_INHERIT
	}
	acl, err := windows.ACLFromEntries([]windows.EXPLICIT_ACCESS{{
		AccessPermissions: qaOwnerFileAccess,
		AccessMode:        windows.SET_ACCESS,
		Inheritance:       flags,
		Trustee: windows.TRUSTEE{TrusteeForm: windows.TRUSTEE_IS_SID, TrusteeType: windows.TRUSTEE_IS_USER,
			TrusteeValue: windows.TrusteeValueFromSID(sid)},
	}}, nil)
	if err != nil {
		return err
	}
	securityInfo := windows.SECURITY_INFORMATION(windows.DACL_SECURITY_INFORMATION | windows.PROTECTED_DACL_SECURITY_INFORMATION)
	if err = windows.SetNamedSecurityInfo(path, windows.SE_FILE_OBJECT, securityInfo, nil, nil, acl, nil); err != nil {
		return err
	}
	descriptor, err := windows.GetNamedSecurityInfo(path, windows.SE_FILE_OBJECT, windows.DACL_SECURITY_INFORMATION)
	if err != nil {
		return fmt.Errorf("read QA key DACL: %w", err)
	}
	if descriptor == nil {
		return fmt.Errorf("missing QA key security descriptor: %w", ErrInvalid)
	}
	control, _, err := descriptor.Control()
	if err != nil {
		return fmt.Errorf("read QA key DACL control: %w", err)
	}
	if control&windows.SE_DACL_PROTECTED == 0 {
		return fmt.Errorf("QA key DACL remains inheritable: %w", ErrInvalid)
	}
	actual, _, err := descriptor.DACL()
	if err != nil {
		return fmt.Errorf("read QA key DACL entries: %w", err)
	}
	if actual == nil || actual.AceCount < 1 || actual.AceCount > 8 {
		count := uint16(0)
		if actual != nil {
			count = actual.AceCount
		}
		return fmt.Errorf("QA key DACL has unexpected ACE count %d: %w", count, ErrInvalid)
	}
	for i := uint32(0); i < uint32(actual.AceCount); i++ {
		var ace *windows.ACCESS_ALLOWED_ACE
		if err = windows.GetAce(actual, i, &ace); err != nil || ace == nil {
			return fmt.Errorf("read QA key ACE %d: %w", i, ErrInvalid)
		}
		sidMatches := (*windows.SID)(unsafe.Pointer(&ace.SidStart)).Equals(sid)
		if ace.Header.AceType != windows.ACCESS_ALLOWED_ACE_TYPE || ace.Mask != qaOwnerFileAccess || !sidMatches {
			return fmt.Errorf("QA key DACL ACE %d failed owner-only check (type=%d mask-match=%t sid-match=%t): %w", i, ace.Header.AceType, ace.Mask == qaOwnerFileAccess, sidMatches, ErrInvalid)
		}
	}
	return nil
}
