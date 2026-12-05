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
	enrollment  *ownedEnrollment
	deadline    uint64
	trustedUTC  func() (time.Time, error)
	monotonicMS func() uint64
}

var _ pipeV2Ticker = inheritedPipeClock{}

// Tick reads the same monotonic base as Sample.
func (c inheritedPipeClock) Tick() uint64 {
	if c.monotonicMS != nil {
		return c.monotonicMS()
	}
	return helperNow()
}

func (c inheritedPipeClock) Sample() (time.Time, uint64, uint64, error) {
	if (c.enrollment == nil && c.trustedUTC == nil) || c.deadline == 0 {
		return time.Time{}, 0, 0, errors.New("shared startup epoch unavailable")
	}
	trustedUTC := c.trustedUTC
	if trustedUTC == nil {
		trustedUTC = func() (time.Time, error) { return checkedTrustNow(c.enrollment.clock) }
	}
	monotonicMS := c.monotonicMS
	if monotonicMS == nil {
		monotonicMS = helperNow
	}
	// Anchor before reading UTC so any delay in the trusted clock read shortens
	// the offer lifetime instead of extending its monotonic cutoff.
	mono := monotonicMS()
	utc, err := trustedUTC()
	if err != nil || c.deadline <= mono || c.deadline-mono > uint64((120*time.Second)/time.Millisecond) {
		return time.Time{}, mono, c.deadline, errors.New("shared startup epoch expired")
	}
	return utc, mono, c.deadline, nil
}

type inheritedCustody struct {
	mu                 sync.Mutex
	deadline           uint64
	transferGeneration uint32
	artifact           *StagedArtifact
	ready              Ready
	relinquished       bool
	now                func() uint64
}

func (c *inheritedCustody) nowMS() uint64 {
	if c.now != nil {
		return c.now()
	}
	return helperNow()
}

func (c *inheritedCustody) Confirm(ctx context.Context, artifact *StagedArtifact, ready Ready) error {
	return c.ConfirmTransfer(ctx, 0, artifact, ready)
}

func (c *inheritedCustody) ConfirmTransfer(ctx context.Context, generation uint32,
	artifact *StagedArtifact, ready Ready) error {
	if ctx == nil || ctx.Err() != nil || artifact == nil || !ready.Valid() {
		return errors.New("startup custody refused")
	}
	// The actor supplies the consumed offer's operation generation. Pair
	// identity is authenticated separately and has its own counter namespace.
	if generation == 0 {
		return errors.New("startup transfer generation mismatch")
	}
	staged := artifact.Handoff()
	if staged.ProfileID != ready.ProfileID || staged.Channel != ready.Channel || staged.Size != ready.Size ||
		staged.SHA256 != ready.SHA256 || staged.Nonce != ready.Nonce ||
		ready.MonotonicDeadlineMS <= c.nowMS() || c.nowMS() >= c.deadline {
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
	if ctx == nil || ctx.Err() != nil || nonce == [16]byte{} || c.nowMS() >= c.deadline {
		return false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	// Offer expiry fences consume, ACK and launch. Readiness is bounded by the
	// independent host deadline after the host has accepted launch.
	return c.transferGeneration != 0 && generation == c.transferGeneration && nonce == c.ready.Nonce &&
		c.nowMS() < c.deadline
}

func (c *inheritedCustody) RelinquishTransfer(ctx context.Context, generation uint32,
	artifact *StagedArtifact, ready Ready) error {
	if ctx == nil || ctx.Err() != nil || artifact == nil || c.nowMS() >= c.deadline {
		return errors.New("startup custody lease expired")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.relinquished || generation == 0 || generation != c.transferGeneration || artifact != c.artifact ||
		ready != c.ready || c.nowMS() >= c.deadline {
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
	custody := &inheritedCustody{deadline: ctx.deadline}
	return ServePipeV2Fixture(context.Background(), conn, enrollment.coordinator, nil, clock,
		custody, custody)
}
