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

type inheritedCustody struct {
	mu                 sync.Mutex
	pairGeneration     uint32
	deadline           uint64
	transferGeneration uint32
	artifact           *StagedArtifact
	ready              Ready
	relinquished       bool
}

func (c *inheritedCustody) Confirm(ctx context.Context, artifact *StagedArtifact, ready Ready) error {
	return c.ConfirmTransfer(ctx, 0, artifact, ready)
}

func (c *inheritedCustody) ConfirmTransfer(ctx context.Context, generation uint32,
	artifact *StagedArtifact, ready Ready) error {
	if ctx == nil || ctx.Err() != nil || artifact == nil || !ready.Valid() {
		return errors.New("startup custody refused")
	}
	if generation == 0 || generation <= c.pairGeneration {
		return errors.New("startup transfer generation mismatch")
	}
	staged := artifact.Handoff()
	if staged.ProfileID != ready.ProfileID || staged.Channel != ready.Channel || staged.Size != ready.Size ||
		staged.SHA256 != ready.SHA256 || staged.Nonce != ready.Nonce ||
		ready.MonotonicDeadlineMS <= helperNow() || helperNow() >= c.deadline {
		return errors.New("startup custody identity mismatch")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.transferGeneration != 0 || c.relinquished {
		return errors.New("startup transfer already bound")
	}
	c.transferGeneration = generation
	c.artifact = artifact
	c.ready = ready
	return nil
}

func (c *inheritedCustody) CorrelatedReady(ctx context.Context, generation uint32, nonce [16]byte) bool {
	if ctx == nil || ctx.Err() != nil || nonce == [16]byte{} || helperNow() >= c.deadline {
		return false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.transferGeneration != 0 && generation == c.transferGeneration && nonce == c.ready.Nonce &&
		helperNow() < c.ready.MonotonicDeadlineMS
}

func (c *inheritedCustody) RelinquishTransfer(ctx context.Context, generation uint32,
	artifact *StagedArtifact, ready Ready) error {
	if ctx == nil || ctx.Err() != nil || artifact == nil || helperNow() >= c.deadline {
		return errors.New("startup custody lease expired")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.relinquished || generation == 0 || generation != c.transferGeneration || artifact != c.artifact ||
		ready != c.ready || helperNow() >= ready.MonotonicDeadlineMS {
		return errors.New("startup custody handoff mismatch")
	}
	if err := artifact.state.relinquish(); err != nil {
		return err
	}
	c.relinquished = true
	return nil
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
	custody := &inheritedCustody{pairGeneration: ctx.generation, deadline: ctx.deadline}
	return ServePipeV2Fixture(context.Background(), conn, enrollment.coordinator, nil, clock,
		custody, custody)
}
