package releasepolicy

import (
	"context"
	"errors"
	"os"
	"strings"
	"syscall"
)

type stateDirectory struct{ fd int }

func openStateDirectory(ctx context.Context, path string) (*stateDirectory, error) {
	const flags = syscall.O_RDONLY | syscall.O_DIRECTORY | syscall.O_NOFOLLOW | syscall.O_CLOEXEC
	fd, err := syscall.Open("/", flags, 0)
	if err != nil {
		return nil, err
	}
	parts := strings.Split(strings.TrimPrefix(path, "/"), "/")
	for i, part := range parts {
		if err := context.Cause(ctx); err != nil {
			syscall.Close(fd)
			return nil, err
		}
		last := i == len(parts)-1
		next, err := syscall.Openat(fd, part, flags, 0)
		if last && errors.Is(err, syscall.ENOENT) {
			err = syscall.Mkdirat(fd, part, 0700)
			if err == nil {
				err = syscall.Fsync(fd)
			}
			if err == nil || errors.Is(err, syscall.EEXIST) {
				next, err = syscall.Openat(fd, part, flags, 0)
			}
		}
		syscall.Close(fd)
		if err != nil {
			return nil, err
		}
		fd = next
		var st syscall.Stat_t
		err = syscall.Fstat(fd, &st)
		ours := st.Uid == uint32(os.Geteuid())
		private := ours && st.Mode&07777 == 0700
		trustedAncestor := (ours || st.Uid == 0) && (st.Mode&0022 == 0 || st.Mode&syscall.S_ISVTX != 0)
		if err != nil || last && !private || !last && !trustedAncestor {
			syscall.Close(fd)
			return nil, ErrStateCorrupt
		}
	}
	var fs syscall.Statfs_t
	if err := syscall.Fstatfs(fd, &fs); err != nil {
		syscall.Close(fd)
		return nil, err
	}
	switch uint32(fs.Type) {
	case 0xef53, 0x58465342, 0x9123683e, 0x1021994, 0x794c7630: // ext, XFS, Btrfs, tmpfs, overlayfs
		return &stateDirectory{fd: fd}, nil
	default:
		syscall.Close(fd)
		return nil, ErrStateCorrupt
	}
}

func (d *stateDirectory) close() { syscall.Close(d.fd) }

func (d *stateDirectory) openRegular(name string, flags int) (*os.File, error) {
	fd, err := syscall.Openat(d.fd, name, flags|syscall.O_NOFOLLOW|syscall.O_CLOEXEC|syscall.O_NONBLOCK, 0600)
	if err != nil {
		return nil, err
	}
	var st syscall.Stat_t
	if syscall.Fstat(fd, &st) != nil || st.Mode&syscall.S_IFMT != syscall.S_IFREG ||
		st.Uid != uint32(os.Geteuid()) || st.Mode&07777 != 0600 || st.Nlink != 1 {
		syscall.Close(fd)
		return nil, ErrStateCorrupt
	}
	return os.NewFile(uintptr(fd), name), nil
}

func (d *stateDirectory) tryLock(name string) (*os.File, error) {
	f, err := d.openRegular(name, syscall.O_RDWR|syscall.O_CREAT)
	if err != nil {
		return nil, err
	}
	err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
	if err == nil {
		return f, nil
	}
	f.Close()
	if errors.Is(err, syscall.EWOULDBLOCK) {
		return nil, nil
	}
	return nil, err
}

func (d *stateDirectory) openRead(name string) (*os.File, error) {
	return d.openRegular(name, syscall.O_RDONLY)
}

func (d *stateDirectory) createTemp(name string) (*os.File, error) {
	return d.openRegular(name, syscall.O_WRONLY|syscall.O_CREAT|syscall.O_EXCL)
}

func (d *stateDirectory) remove(name string) { syscall.Unlinkat(d.fd, name) }

func (d *stateDirectory) replace(temp, name string) error {
	if err := syscall.Renameat(d.fd, temp, d.fd, name); err != nil {
		return ErrStateCorrupt
	}
	if err := syscall.Fsync(d.fd); err != nil {
		return ErrStateDurability
	}
	return nil
}
