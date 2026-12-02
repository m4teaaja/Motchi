//go:build !windows

package repository

import (
	"os"
	"path/filepath"
)

func secureQADirectory(directory string) error {
	if err := os.Chmod(directory, 0700); err != nil {
		return err
	}
	entries, err := os.ReadDir(directory)
	if err != nil {
		return err
	}
	for _, entry := range entries {
		path := filepath.Join(directory, entry.Name())
		info, err := os.Lstat(path)
		if err != nil || !info.Mode().IsRegular() {
			return ErrInvalid
		}
		if err = os.Chmod(path, 0600); err != nil {
			return err
		}
		info, err = os.Lstat(path)
		if err != nil || info.Mode().Perm()&0077 != 0 {
			return ErrInvalid
		}
	}
	info, err := os.Lstat(directory)
	if err != nil || !info.IsDir() || info.Mode().Perm()&0077 != 0 {
		return ErrInvalid
	}
	return nil
}
