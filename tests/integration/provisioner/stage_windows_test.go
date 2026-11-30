package provisioner_test

import (
	"context"
	"encoding/binary"
	"io"
	"os"
	"path/filepath"
	"syscall"
	"testing"

	"github.com/m4teaaja/Motchi/client/provisioner"
	"github.com/m4teaaja/Motchi/release/policy"
	"golang.org/x/sys/windows"
)

func TestWindowsStagingHandleDeniesFileAndAncestorReplacement(t *testing.T) {
	ctx := bounded(t)
	root := t.TempDir()
	dir := filepath.Join(root, releasepolicy.Digest(payload))
	path := filepath.Join(dir, "runtime.part")
	svc := &fixtureService{download: func(_ context.Context, w io.Writer) error {
		_, err := w.Write(payload)
		if err != nil {
			return err
		}
		if file, err := os.OpenFile(path, os.O_WRONLY, 0); err == nil {
			_ = file.Close()
			t.Error("second writer obtained access")
		}
		for _, name := range []string{path, dir, root} {
			if err := os.Rename(name, name+".moved"); err == nil {
				t.Error("Windows allowed replacement of pinned staging identity")
				if restoreErr := os.Rename(name+".moved", name); restoreErr != nil {
					return restoreErr
				}
			}
		}
		return nil
	}}
	c := coordinator(t, root, svc, fakeVerifier{})
	authenticate(t, ctx, c, 1)
	a, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
	must(t, err)
	must(t, a.Close())
	emptyStage(t, root)
}

func TestWindowsRejectsReparseStagingRoot(t *testing.T) {
	ctx := bounded(t)
	realRoot := t.TempDir()
	link := filepath.Join(t.TempDir(), "stage-link")
	makeJunction(t, link, realRoot)
	c := coordinator(t, link, &fixtureService{}, fakeVerifier{})
	authenticate(t, ctx, c, 1)
	a, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
	code(t, err, provisioner.CodeStaging)
	if a != nil {
		t.Fatal("reparse staging root returned a handoff")
	}
	emptyStage(t, realRoot)
}

func makeJunction(t *testing.T, path, target string) {
	t.Helper()
	must(t, os.Mkdir(path, 0700))
	pathName, err := syscall.UTF16PtrFromString(path)
	must(t, err)
	h, err := syscall.CreateFile(pathName, syscall.GENERIC_WRITE, 0, nil, syscall.OPEN_EXISTING,
		0x02000000|syscall.FILE_FLAG_OPEN_REPARSE_POINT, 0)
	must(t, err)
	defer syscall.CloseHandle(h)
	substitute, err := syscall.UTF16FromString(`\??\` + target)
	must(t, err)
	printable, err := syscall.UTF16FromString(target)
	must(t, err)
	// The NTFS mount point layout stores UTF-16 byte offsets from PathBuffer.
	const prefix = 16
	data := make([]byte, prefix+2*(len(substitute)+len(printable)))
	binary.LittleEndian.PutUint32(data, windows.IO_REPARSE_TAG_MOUNT_POINT)
	binary.LittleEndian.PutUint16(data[4:], uint16(len(data)-8))
	binary.LittleEndian.PutUint16(data[10:], uint16(2*(len(substitute)-1)))
	binary.LittleEndian.PutUint16(data[12:], uint16(2*len(substitute)))
	binary.LittleEndian.PutUint16(data[14:], uint16(2*(len(printable)-1)))
	for i, char := range append(substitute, printable...) {
		binary.LittleEndian.PutUint16(data[prefix+2*i:], char)
	}
	var returned uint32
	must(t, syscall.DeviceIoControl(h, windows.FSCTL_SET_REPARSE_POINT, &data[0], uint32(len(data)), nil, 0, &returned, nil))
}
