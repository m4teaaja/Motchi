//go:build !windows

package service

import (
	"os"
	"path/filepath"
)

func replaceJournalHead(source, destination, dir string) error {
	if err := os.Rename(source, destination); err != nil {
		return err
	}
	d, err := os.Open(filepath.Clean(dir))
	if err != nil {
		return err
	}
	syncErr := d.Sync()
	closeErr := d.Close()
	if syncErr != nil {
		return syncErr
	}
	return closeErr
}
