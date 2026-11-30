package provisioner

import (
	"context"
	"errors"
	"io"
	"os"
	"os/exec"
	"testing"
	"time"
)

type shortWriter struct{}

func (shortWriter) Write(p []byte) (int, error) { return len(p) - 1, nil }

func TestBoundedWriterLatchesPartialWrite(t *testing.T) {
	w := &boundedWriter{w: shortWriter{}, limit: 16, ctx: context.Background()}
	n, err := w.Write([]byte("abcdef"))
	var f *Failure
	if n != 5 || !errors.As(err, &f) || f.Code != CodeStaging || !errors.Is(err, io.ErrShortWrite) {
		t.Fatal("partial write did not latch a staging failure")
	}
	if n, err := w.Write([]byte("g")); n != 0 || !errors.Is(err, io.ErrShortWrite) {
		t.Fatal("continued after partial write")
	}
	if n, err := w.finish(); n != 5 || !errors.Is(err, io.ErrShortWrite) {
		t.Fatal("quiescence erased write fault")
	}
	if _, err := w.Write([]byte("h")); !errors.Is(err, io.ErrClosedPipe) {
		t.Fatal("writer remained usable")
	}
}

const leaseFixtureEnv = "MOTCHI_S06_LEASE_FIXTURE_DIR"

func TestFixtureLeaseAcrossProcesses(t *testing.T) {
	if root := os.Getenv(leaseFixtureEnv); root != "" {
		release, err := acquireLease(root, true)
		if release != nil {
			_ = release()
		}
		if !errors.Is(err, errLeaseHeld) {
			t.Fatalf("child acquired in-use lease or failed differently: %v", err)
		}
		return
	}
	root := t.TempDir()
	release, err := acquireLease(root, true)
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		if release != nil {
			_ = release()
		}
	}()
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	ctx, stop := context.WithTimeout(context.Background(), 5*time.Second)
	defer stop()
	cmd := exec.CommandContext(ctx, self, "-test.run=^TestFixtureLeaseAcrossProcesses$", "-test.count=1")
	cmd.Env = []string{leaseFixtureEnv + "=" + root}
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("cross-process fixture: %v: %s", err, out)
	}
	if err = release(); err != nil {
		t.Fatal(err)
	}
	release, err = acquireLease(root, true)
	if err != nil {
		t.Fatal(err)
	}
}
