//go:build windows

package provisioner

import (
	"context"
	"errors"
	"net"
	"os"
	"sync"
	"time"
)

type inheritedPipeConn struct {
	in       *os.File
	out      *os.File
	closeOne sync.Once
}

type inheritedPipeAddr string

func (a inheritedPipeAddr) Network() string              { return "inherited-pipe-v2" }
func (a inheritedPipeAddr) String() string               { return string(a) }
func (c *inheritedPipeConn) Read(p []byte) (int, error)  { return c.in.Read(p) }
func (c *inheritedPipeConn) Write(p []byte) (int, error) { return c.out.Write(p) }
func (c *inheritedPipeConn) LocalAddr() net.Addr         { return inheritedPipeAddr("helper") }
func (c *inheritedPipeConn) RemoteAddr() net.Addr        { return inheritedPipeAddr("shell") }

// The native parent owns the exact monotonic host cutoff and terminates this
// one-process job at that cutoff. Deadline enforcement here remains in the
// protocol context; these methods exist only to satisfy the transport-neutral
// connection seam over inherited synchronous Windows handles.
func (c *inheritedPipeConn) SetDeadline(time.Time) error      { return nil }
func (c *inheritedPipeConn) SetReadDeadline(time.Time) error  { return nil }
func (c *inheritedPipeConn) SetWriteDeadline(time.Time) error { return nil }
func (c *inheritedPipeConn) Close() error {
	var result error
	c.closeOne.Do(func() {
		result = errors.Join(c.in.Close(), c.out.Close())
	})
	return result
}

type inheritedPipeClock struct {
	enrollment *ownedEnrollment
	deadline   uint64
}

func (c inheritedPipeClock) Sample() (time.Time, uint64, uint64, error) {
	if c.enrollment == nil || c.deadline == 0 {
		return time.Time{}, 0, 0, errors.New("shared startup epoch unavailable")
	}
	utc, err := checkedTrustNow(c.enrollment.clock)
	mono := helperNow()
	if err != nil || c.deadline <= mono || c.deadline-mono > uint64((120*time.Second)/time.Millisecond) {
		return time.Time{}, mono, c.deadline, errors.New("shared startup epoch expired")
	}
	return utc, mono, c.deadline, nil
}

type inheritedCustody struct{}

func (inheritedCustody) Confirm(ctx context.Context, artifact *StagedArtifact, ready Ready) error {
	if ctx == nil || ctx.Err() != nil || artifact == nil || !ready.Valid() {
		return errors.New("startup custody refused")
	}
	staged := artifact.Handoff()
	if staged.ProfileID != ready.ProfileID || staged.Channel != ready.Channel || staged.Size != ready.Size ||
		staged.SHA256 != ready.SHA256 || staged.Nonce != ready.Nonce ||
		ready.MonotonicDeadlineMS <= helperNow() {
		return errors.New("startup custody identity mismatch")
	}
	return nil
}

type inheritedReadiness struct {
	generation uint32
	deadline   uint64
}

func (r inheritedReadiness) CorrelatedReady(ctx context.Context, generation uint32, nonce [16]byte) bool {
	return ctx != nil && ctx.Err() == nil && generation == r.generation && nonce != [16]byte{} &&
		helperNow() < r.deadline
}

func runConfiguredInheritedHelper(enrollment *ownedEnrollment) error {
	if enrollment == nil || enrollment.coordinator == nil {
		return runInheritedHelper()
	}
	ctx, err := acceptHelperPair(os.Stdin, os.Stdout, helperNow, uint32(os.Getpid()))
	if err != nil {
		return err
	}
	conn := &inheritedPipeConn{in: os.Stdin, out: os.Stdout}
	clock := inheritedPipeClock{enrollment: enrollment, deadline: ctx.deadline}
	readiness := inheritedReadiness{generation: ctx.generation, deadline: ctx.deadline}
	return ServePipeV2Fixture(context.Background(), conn, enrollment.coordinator, nil, clock,
		inheritedCustody{}, readiness)
}
