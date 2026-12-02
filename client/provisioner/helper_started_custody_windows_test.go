//go:build windows

package provisioner

import (
	"context"
	"encoding/binary"
	"net"
	"os"
	"path/filepath"
	"syscall"
	"testing"
	"time"
	"unsafe"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type startedCustodyClock struct {
	started time.Time
	mono    uint64
	host    uint64
}

func (c startedCustodyClock) Sample() (time.Time, uint64, uint64, error) {
	return time.Now().UTC(), c.mono + uint64(time.Since(c.started)/time.Millisecond), c.host, nil
}

func TestPipeV2StartedUsesConsumedGenerationAndTransfersStageCleanup(t *testing.T) {
	base, err := localAppDataPath()
	if err != nil {
		t.Fatal("LocalAppData unavailable")
	}
	root, err := os.MkdirTemp(base, "MotchiStartedCustody-")
	if err != nil {
		t.Fatal("owned QA stage root unavailable")
	}
	defer os.RemoveAll(root)

	payload := []byte("owned Windows runtime custody fixture")
	digest := policy.Digest(payload)
	target := digest + ".exe"
	now := time.Now().UTC()
	c := &Coordinator{fixture: true, service: &pipeTestService{target: target, bytes: payload},
		verifier: pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Hour)},
		host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631,
			ABIMajor: 1}, root: root, now: func() time.Time { return now }, timeout: time.Minute,
		lease: func() error { return nil }}
	oldCreateStage := createStageFunc
	var staged *stagedFile
	createStageFunc = func(ctx context.Context, base, hash string) (*stagedFile, error) {
		created, err := oldCreateStage(ctx, base, hash)
		staged = created
		return created, err
	}
	t.Cleanup(func() { createStageFunc = oldCreateStage })

	start := time.Now()
	startMS := helperNow()
	deadline := startMS + 60_000
	clock := startedCustodyClock{started: start, mono: startMS, host: deadline}
	custody := &inheritedCustody{pairGeneration: 1, deadline: deadline}
	server, client := net.Pipe()
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- ServePipeV2Fixture(ctx, server, c,
			func(context.Context, byte, bool) (Session, []Channel, error) {
				return Session("fixture-session"), []Channel{Dev}, nil
			}, clock, custody, custody)
	}()

	if err := writeController(client, p2Hello, 0, 1, []byte{0, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2DeviceAuth, 1, 2, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	if _, err := readProvider(client); err != nil {
		t.Fatal(err)
	}
	if err := writeController(client, p2Select, 2, 3, []byte{3, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	var offer []byte
	for offer == nil {
		frame, err := readProvider(client)
		if err != nil {
			t.Fatal(err)
		}
		if binary.LittleEndian.Uint16(frame[6:8]) == p2ArtifactReady {
			offer = frame
		}
	}
	nonce := append([]byte(nil), offer[24+48:24+64]...)
	if err := writeController(client, p2ConsumeReady, 2, 4, nonce); err != nil {
		t.Fatal(err)
	}
	if frame, err := readProvider(client); err != nil || binary.LittleEndian.Uint16(frame[6:8]) != p2ReadyConsumed {
		t.Fatalf("READY_CONSUMED: frame=%v err=%v", frame, err)
	}
	if err := writeController(client, p2Outcome, 2, 5, []byte{1, 0, 0, 0}); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("valid Started for SELECT generation 2 was rejected: %v", err)
		}
	case <-ctx.Done():
		t.Fatal("helper did not finish the Started ownership handoff")
	}
	if staged == nil || !staged.relinquished || staged.file != nil {
		t.Fatal("helper did not relinquish its staging handle after correlated Started")
	}
	if got := custody.transferGeneration; got != 2 {
		t.Fatalf("bound transfer generation=%d, want the consumed SELECT generation 2", got)
	}
	stagePath := filepath.Join(root, digest, "runtime.part")
	if _, err := os.Stat(stagePath); err != nil {
		t.Fatalf("helper cleanup deleted the image before supervisor retirement: %v", err)
	}
	if err := os.Remove(stagePath); err != nil {
		t.Fatalf("supervisor could not retire relinquished exact image: %v", err)
	}
	if err := os.Remove(filepath.Dir(stagePath)); err != nil {
		t.Fatalf("supervisor could not retire exact digest directory: %v", err)
	}
}

func TestInheritedProfileLeaseDoesNotReleaseSupervisorEvent(t *testing.T) {
	old := inheritedProfileLease
	inheritedProfileLease = false
	t.Cleanup(func() { inheritedProfileLease = old })
	name, err := syscall.UTF16PtrFromString("Local\\Motchi.Standalone.SupervisorLeaseRegression")
	if err != nil {
		t.Fatal(err)
	}
	h, _, callErr := createEvent.Call(0, 1, 0, uintptr(unsafe.Pointer(name)))
	if h == 0 {
		t.Fatalf("create test event: %v", callErr)
	}
	event := syscall.Handle(h)
	defer syscall.CloseHandle(event)
	if !adoptInheritedProfileLease(uintptr(event)) {
		t.Fatal("did not adopt an unsignaled inherited supervisor event")
	}
	release, err := acquireLease(t.TempDir(), false)
	if err != nil {
		t.Fatalf("inherited profile lease was not reused: %v", err)
	}
	if err := release(); err != nil {
		t.Fatalf("no-op helper lease release failed: %v", err)
	}
	result, _, _ := waitForSingleObject.Call(uintptr(event), 0)
	if result != 258 {
		t.Fatalf("helper release signaled or closed supervisor event, wait=%d", result)
	}
}
