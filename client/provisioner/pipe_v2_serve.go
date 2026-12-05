package provisioner

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"net"
	"sync"
	"time"
)

// V2Readiness is the host's local Runtime V1 readiness correlation hook; it is
// a fixture seam until the approved Windows launch boundary exists.
type V2Readiness interface {
	CorrelatedReady(context.Context, uint32, [16]byte) bool
}

// V2Authenticator is a synthetic, nonpersistent authentication callback used
// only with NewFixture and no coordinator-owned authenticator.
type V2Authenticator func(context.Context, byte, bool) (Session, []Channel, error)
type v2Input struct {
	frame  pipeV2Frame
	err    error
	readAt time.Time
}
type v2Result struct {
	artifact *StagedArtifact
	channels []Channel
	err      error
}

// v2ConsumeResult carries the outcome of an asynchronous consume so the actor
// stays responsive to CANCEL while custody confirmation is in flight.
type v2ConsumeResult struct {
	ack      pipeV2Frame
	deadline time.Time
	err      error
}
type v2ReadinessResult struct {
	ready       bool
	completedAt time.Time
}
type v2Writer struct {
	conn net.Conn
	seq  uint32
	// genFrames holds the shared combined per-generation frame budgets.
	// generation identifies the active generation for egress accounting.
	// HELLO_ACK and other generation-0 frames never count against it.
	genFrames  map[uint32]uint32
	generation uint32
	cutoff     time.Time
}

func newPipeGenerationContext(parent context.Context) (context.Context, context.CancelFunc) {
	return context.WithCancel(parent)
}

func (w *v2Writer) send(kind uint16, g uint32, p []byte) error {
	return w.sendBy(kind, g, p, time.Now().Add(pipeWriteTimeout))
}

// sendBy bounds the write by an explicit deadline. Cancellation ACKs use the
// latched cleanup deadline so an ACK cannot complete after it.
func (w *v2Writer) sendBy(kind uint16, g uint32, p []byte, deadline time.Time) error {
	if !w.cutoff.IsZero() {
		deadline = minDeadline(deadline, w.cutoff)
	}
	if !time.Now().Before(deadline) {
		return context.DeadlineExceeded
	}
	if w.seq == math.MaxUint32 {
		return pipeFault("bad_sequence")
	}
	w.seq++
	if err := w.countFrame(g); err != nil {
		return err
	}
	raw, err := encodePipeV2Frame(pipeV2Frame{kind: kind, seq: w.seq, generation: g, payload: p})
	if err != nil {
		return err
	}
	if err = w.conn.SetWriteDeadline(deadline); err != nil {
		return err
	}
	for len(raw) > 0 {
		n, e := w.conn.Write(raw)
		if e != nil {
			return e
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		raw = raw[n:]
	}
	if !time.Now().Before(deadline) {
		return context.DeadlineExceeded
	}
	return nil
}

// countFrame charges one egress frame against the active generation's combined
// budget and faults on overflow. Generation-0 control frames are not counted.
func (w *v2Writer) countFrame(g uint32) error {
	if g != w.generation {
		return nil
	}
	return chargeGenerationFrame(w.genFrames, g)
}

// chargeGenerationFrame bills one ingress or egress frame against its
// generation's combined budget. Generation-0 control frames are not billed.
func chargeGenerationFrame(frames map[uint32]uint32, generation uint32) error {
	if frames == nil || generation == 0 {
		return nil
	}
	frames[generation]++
	if frames[generation] > pipeV2MaxFramesPerGeneration {
		return pipeFault("frame_budget")
	}
	return nil
}

// sendEvent emits a STATE or PROGRESS frame for the mailbox event.
func (w *v2Writer) sendEvent(e Event) error {
	switch e.Kind {
	case EventState:
		return w.send(p2State, e.Generation, []byte{byte(e.Stage), 0, 0, 0})
	case EventProgress:
		p := make([]byte, 24)
		p[0] = byte(e.Stage)
		binary.LittleEndian.PutUint64(p[8:], e.Done)
		binary.LittleEndian.PutUint64(p[16:], e.Total)
		return w.send(p2Progress, e.Generation, p)
	}
	return nil
}

// drainEvents sends every queued STATE/PROGRESS frame so ordered state reaches
// the consumer before a terminal offer or entitlements frame.
func (w *v2Writer) drainEvents(events *Events, generation uint32) error {
	if events == nil {
		return nil
	}
	for {
		select {
		case e := <-events.Receive():
			if e.Generation != generation {
				continue
			}
			if err := w.sendEvent(e); err != nil {
				return err
			}
		default:
			return nil
		}
	}
}

// ServePipeV2Fixture runs the provider over an already paired owned QA stream.
// Pair installation, inherited clock qualification and custody proof remain
// fixture inputs; this function never discovers peers or creates processes.
func ServePipeV2Fixture(parent context.Context, conn net.Conn, c *Coordinator, auth V2Authenticator, clock PipeV2Clock, custody V2Custody, readiness V2Readiness) (err error) {
	if parent == nil || conn == nil || c == nil || clock == nil {
		return pipeFault("invalid_field")
	}
	var authenticate authFunc
	var cleaner AuthenticationCommitCleaner
	switch {
	case c.auth != nil:
		if _, enrolled := c.auth.(*HTTPV2Authenticator); !c.fixture && !enrolled {
			return pipeFault("invalid_field")
		}
		authenticate = c.auth.Authenticate
		cleaner, _ = c.auth.(AuthenticationCommitCleaner)
	case c.fixture && auth != nil:
		authenticate = func(ctx context.Context, credential DeviceCredential) (Session, []Channel, error) {
			return auth(ctx, credential[0], credential[1] != 0)
		}
	default:
		return pipeFault("invalid_field")
	}
	anchor := time.Now()
	utc, mono, host, err := clock.Sample()
	if err != nil || utc.IsZero() || host <= mono || host-mono > uint64(MaxAttempt/time.Millisecond) {
		_ = conn.Close()
		return failure(StageAuthenticate, CodeInvalidInput, err)
	}
	ctx, stop := context.WithDeadline(parent, anchor.Add(time.Duration(host-mono)*time.Millisecond))
	hostDeadline, _ := ctx.Deadline()
	if err := ctx.Err(); err != nil {
		stop()
		_ = conn.Close()
		return err
	}
	pipe := &pipeRun{stop: stop, done: make(chan struct{})}
	if err := c.bindPipe(pipe); err != nil {
		stop()
		return err
	}
	// Close interrupts blocked I/O when the coordinator or deadline fences the
	// stream. The coordinator still waits for actor and worker retirement.
	stopIO := context.AfterFunc(ctx, func() { _ = conn.Close() })
	input := make(chan v2Input, 1)
	readerDone := make(chan struct{})
	var workers sync.WaitGroup
	var consumeCh <-chan v2ConsumeResult
	var readinessCh <-chan v2ReadinessResult
	var cancelGeneration context.CancelFunc
	var cancelTimer *time.Timer
	var cancelDeadline time.Time
	go func() {
		defer close(readerDone)
		for {
			if e := conn.SetReadDeadline(minDeadline(time.Now().Add(pipeIdleTimeout), hostDeadline)); e != nil {
				select {
				case input <- v2Input{err: e}:
				case <-ctx.Done():
				}
				return
			}
			f, e := readPipeV2Frame(conn, true)
			select {
			case input <- v2Input{frame: f, err: e, readAt: time.Now()}:
			case <-ctx.Done():
				wipe(f.payload)
				return
			}
			if e != nil {
				return
			}
		}
	}()
	defer func() {
		if cancelGeneration != nil {
			cancelGeneration()
		}
		if cancelTimer != nil {
			cancelTimer.Stop()
		}
		stop()
		stopIO()
		_ = conn.Close()
		<-readerDone
		select {
		case in := <-input:
			wipe(in.frame.payload)
		default:
		}
		go func() {
			workers.Wait()
			close(pipe.done)
		}()
		closeBy := minDeadline(time.Now().Add(2*time.Second), hostDeadline)
		if !cancelDeadline.IsZero() {
			closeBy = minDeadline(closeBy, cancelDeadline)
		}
		cc, cancel := context.WithDeadline(context.Background(), closeBy)
		cleanupErr := c.Close(cc)
		cancel()
		err = errors.Join(err, cleanupErr)
	}()
	var random [8]byte
	if _, e := rand.Read(random[:]); e != nil {
		return e
	}
	connection := binary.LittleEndian.Uint64(random[:])
	if connection == 0 {
		connection = 1
	}
	genFrames := make(map[uint32]uint32)
	// Shared budget for lower generations that were skipped and never opened, so
	// distinct stale IDs cannot allocate counters without bound.
	var skippedFrames uint32
	w := v2Writer{conn: conn, genFrames: genFrames, cutoff: hostDeadline}
	var inSeq, lastGen, activeGen uint32
	var cancelOp context.CancelFunc
	var generationCtx context.Context
	var events *Events
	var result <-chan v2Result
	var offer *pendingOffer
	var authMode byte
	var consumed, cancelling bool
	var cancelCh <-chan time.Time
	// The auth operation has published its grants, but this generation still
	// owns the session until SELECT takes it, a fresh auth replaces it, or
	// CANCEL retires it.
	var awaitingSelection bool
	seenNonces := map[[16]byte]bool{}
	first := true
	// cancelCleanup latches the actor's cancellation timer: it bounds the
	// cleanup callback and the CANCELLED ACK write by the same latched deadline
	// and emits exactly one CANCELLED only after proven cleanup strictly before
	// it. Settlement clears every offer field so a later generation cannot be
	// rejected by a stale consumed flag.
	cancelCleanup := func(gen uint32, artifact *StagedArtifact) error {
		if cancelTimer != nil {
			cancelTimer.Stop()
			cancelTimer = nil
			cancelCh = nil
		}
		cc, cancel := context.WithDeadline(ctx, cancelDeadline)
		defer cancel()
		cleanup := make(chan error, 1)
		workers.Go(func() { cleanup <- c.settleCancellation(cc, gen, artifact) })
		var e error
		select {
		case e = <-cleanup:
		case <-cc.Done():
			e = cc.Err()
		}
		if e != nil || !time.Now().Before(cancelDeadline) {
			return failure(StageCancelled, CodeStaging, e)
		}
		if err := w.sendBy(p2Cancelled, gen, nil, cancelDeadline); err != nil {
			return err
		}
		cancelDeadline = time.Time{}
		if cancelGeneration != nil {
			cancelGeneration()
			cancelGeneration = nil
		}
		activeGen = 0
		events = nil
		result = nil
		offer = nil
		consumed = false
		cancelling = false
		awaitingSelection = false
		return nil
	}
	for {
		var eventCh <-chan Event
		if events != nil && !cancelling {
			eventCh = events.Receive()
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-cancelCh:
			// A consume callback may still own staging. Fence the connection
			// and let Close join the worker before cleanup.
			cancelCh = nil
			if consumeCh != nil || readinessCh != nil {
				return failure(StageCancelled, CodeStaging, errors.New("generation custody did not quiesce"))
			}
			if err := cancelCleanup(activeGen, nil); err != nil {
				return err
			}
			offer = nil
		case in := <-input:
			if err := ctx.Err(); err != nil {
				wipe(in.frame.payload)
				return err
			}
			if in.err != nil {
				wipe(in.frame.payload)
				if in.err == io.EOF && (activeGen == 0 || awaitingSelection) {
					return nil
				}
				return in.err
			}
			f := in.frame
			if inSeq == math.MaxUint32 || f.seq != inSeq+1 {
				wipe(f.payload)
				return pipeFault("bad_sequence")
			}
			inSeq = f.seq
			if first {
				first = false
				if f.kind != p2Hello {
					return pipeFault("handshake_required")
				}
				if e := w.send(p2HelloAck, 0, make([]byte, 8)); e != nil {
					return e
				}
				continue
			}
			if f.generation > lastGen && f.kind != p2DeviceAuth && f.kind != p2Select {
				wipe(f.payload)
				return pipeFault("bad_generation")
			}
			// Every non-control ingress frame is charged to its own generation
			// before stale generations are ignored. Retired counts remain attached
			// to the pair so stale-frame floods cannot evade the contract budget.
			if _, opened := genFrames[f.generation]; f.generation != 0 && f.generation < lastGen && !opened {
				if skippedFrames++; skippedFrames > pipeV2MaxFramesPerGeneration {
					wipe(f.payload)
					return pipeFault("frame_budget")
				}
			} else if err := chargeGenerationFrame(genFrames, f.generation); err != nil {
				wipe(f.payload)
				return err
			}
			if f.generation != 0 && f.generation < lastGen {
				wipe(f.payload)
				continue
			}
			switch f.kind {
			case p2DeviceAuth, p2Select:
				if (activeGen != 0 && !awaitingSelection) || offer != nil || f.generation <= lastGen {
					return pipeFault("bad_generation")
				}
				lastGen, activeGen, awaitingSelection = f.generation, f.generation, false
				w.generation = f.generation
				opctx, cancel := context.WithCancel(ctx)
				cancelOp = cancel
				generationCtx, cancelGeneration = newPipeGenerationContext(ctx)
				ev := NewEvents()
				ch := make(chan v2Result, 1)
				events, result = ev, ch
				if f.kind == p2DeviceAuth {
					credential := append(DeviceCredential(nil), f.payload[:2]...)
					authMode = credential[0]
					wipe(f.payload)
					go func(g uint32) {
						chs, e := c.authenticate(opctx, g, credential, authenticate, cleaner, ev, pipe)
						ch <- v2Result{channels: chs, err: e}
					}(f.generation)
				} else {
					channel := []Channel{"", Stable, Beta, Dev}[f.payload[0]]
					wipe(f.payload)
					go func(g uint32) {
						a, e := c.provision(opctx, g, channel, "", true, ev, pipe)
						ch <- v2Result{artifact: a, err: e}
					}(f.generation)
				}
			case p2Cancel:
				wipe(f.payload)
				if f.generation != activeGen || activeGen == 0 {
					continue
				}
				if !cancelling {
					// The read timestamp includes time spent queued behind a write.
					cancelDeadline = minDeadline(in.readAt.Add(2*time.Second), hostDeadline)
					if !time.Now().Before(cancelDeadline) {
						return failure(StageCancelled, CodeStaging, context.DeadlineExceeded)
					}
					cancelling = true
					cancelTimer = time.NewTimer(time.Until(cancelDeadline))
					cancelCh = cancelTimer.C
					if cancelOp != nil {
						cancelOp()
					}
					if cancelGeneration != nil {
						cancelGeneration()
						cancelGeneration = nil
					}
					c.Cancel(f.generation)
				}
				switch {
				case offer != nil:
					if consumeCh == nil && readinessCh == nil {
						if err := cancelCleanup(f.generation, offer.artifact); err != nil {
							return err
						}
						offer = nil
					}
				case result == nil:
					// A published session or reported cleanup obligation remains
					// owned by this generation even after its worker has returned.
					if err := cancelCleanup(f.generation, nil); err != nil {
						return err
					}
				}
			case p2ConsumeReady:
				if offer == nil || cancelling || consumed || consumeCh != nil {
					wipe(f.payload)
					return pipeFault("unexpected_type")
				}
				nonce := append([]byte(nil), f.payload...)
				wipe(f.payload)
				// Capture the offer and generation by value: the actor reassigns
				// offer on cancellation, and the goroutine must observe the offer
				// that admitted this consume, never a later nil.
				o, g := offer, f.generation
				seq := w.seq + 1
				ch := make(chan v2ConsumeResult, 1)
				consumeCh = ch
				consumeCtx := generationCtx
				workers.Go(func() {
					ack, deadline, e := o.consume(consumeCtx, connection, g, nonce, clock, custody, seq)
					wipe(nonce)
					ch <- v2ConsumeResult{ack: ack, deadline: deadline, err: e}
				})
			case p2Outcome:
				outcome := f.payload[0]
				wipe(f.payload)
				if offer == nil || !consumed || f.generation != activeGen || readinessCh != nil {
					return pipeFault("unexpected_type")
				}
				// Consume and image creation are offer-bound. The host reports
				// started after readiness, under the original host deadline.
				if !in.readAt.Before(hostDeadline) {
					return context.DeadlineExceeded
				}
				if outcome == 1 {
					if readiness == nil || generationCtx == nil {
						return pipeFault("unexpected_type")
					}
					g, nonce := f.generation, offer.ready.Nonce
					ch := make(chan v2ReadinessResult, 1)
					readinessCh = ch
					readyCtx := generationCtx
					workers.Go(func() {
						ready := readiness.CorrelatedReady(readyCtx, g, nonce)
						ch <- v2ReadinessResult{ready: ready, completedAt: time.Now()}
					})
					continue
				}
				if e := c.closeStage(offer.artifact.state); e != nil {
					return e
				}
				offer = nil
				activeGen = 0
				if cancelGeneration != nil {
					cancelGeneration()
					cancelGeneration = nil
				}
				events = nil
				result = nil
				consumed = false
			case p2Shutdown:
				wipe(f.payload)
				return nil
			default:
				wipe(f.payload)
				return pipeFault("unexpected_type")
			}
		case rr := <-readinessCh:
			readinessCh = nil
			if cancelling {
				if offer == nil {
					return failure(StageCancelled, CodeStaging, errors.New("readiness custody lost"))
				}
				if err := cancelCleanup(activeGen, offer.artifact); err != nil {
					return err
				}
				continue
			}
			if !rr.completedAt.Before(hostDeadline) {
				return context.DeadlineExceeded
			}
			if !rr.ready || ctx.Err() != nil || offer == nil || !consumed {
				return pipeFault("unexpected_type")
			}
			if transfer, ok := custody.(V2TransferCustody); ok {
				if err := transfer.RelinquishTransfer(generationCtx, activeGen, offer.artifact, offer.ready); err != nil {
					return failure(StageVerifyArtifact, CodeStaging, err)
				}
				// The fixed helper exits after transferring staged cleanup to the
				// supervisor. This process exit is the native side's handoff proof.
				return nil
			}
			if err := c.closeStage(offer.artifact.state); err != nil {
				return err
			}
			offer = nil
			activeGen = 0
			if cancelGeneration != nil {
				cancelGeneration()
				cancelGeneration = nil
			}
			events = nil
			result = nil
			consumed = false
		case e := <-eventCh:
			if e.Generation != activeGen {
				continue
			}
			if e.Kind == EventState {
				if err := w.send(p2State, e.Generation, []byte{byte(e.Stage), 0, 0, 0}); err != nil {
					return err
				}
			}
			if e.Kind == EventProgress {
				p := make([]byte, 24)
				p[0] = byte(e.Stage)
				binary.LittleEndian.PutUint64(p[8:], e.Done)
				binary.LittleEndian.PutUint64(p[16:], e.Total)
				if err := w.send(p2Progress, e.Generation, p); err != nil {
					return err
				}
			}
		case r := <-result:
			if cancelOp != nil {
				cancelOp()
				cancelOp = nil
			}
			if cancelling {
				if err := cancelCleanup(activeGen, r.artifact); err != nil {
					return err
				}
				continue
			}
			if r.err != nil {
				var p [24]byte
				var f *Failure
				if errors.As(r.err, &f) {
					binary.LittleEndian.PutUint16(p[:2], uint16(f.Code))
					if f.Retryable {
						p[2] = 1
					}
					p[3] = byte(f.Stage)
				} else {
					binary.LittleEndian.PutUint16(p[:2], uint16(CodeInternal))
					p[3] = byte(StageAuthenticate)
				}
				if e := w.send(p2Error, activeGen, p[:]); e != nil {
					return e
				}
				events = nil
				result = nil
				if f != nil && (f.Code == CodeSessionExpired || f.refreshClearPending) {
					// Keep CANCEL admission open until the coordinator settles
					// a protected session error or an unretired refresh credential.
					continue
				}
				if cancelGeneration != nil {
					cancelGeneration()
					cancelGeneration = nil
				}
				activeGen = 0
				continue
			}
			if r.artifact != nil {
				// Drain ordered STATE/PROGRESS frames so the consumer observes
				// VerifyArtifact before the pending offer.
				if err := w.drainEvents(events, activeGen); err != nil {
					return err
				}
				var e error
				offer, e = newPendingOffer(r.artifact, connection, activeGen, clock, host)
				if e != nil {
					return e
				}
				if seenNonces[offer.ready.Nonce] {
					return pipeFault("nonce_reused")
				}
				seenNonces[offer.ready.Nonce] = true
				frame, e := offer.offerFrame(w.seq + 1)
				if e != nil {
					return e
				}
				if e = w.send(frame.kind, frame.generation, frame.payload); e != nil {
					return e
				}
				events = nil
				result = nil
				continue
			}
			p := []byte{v2ResultMode(authMode), byte(len(r.channels))}
			for _, ch := range r.channels {
				p = append(p, channelID(ch))
			}
			if !c.admitPipeWrite(pipe, activeGen) {
				return context.Canceled
			}
			if e := w.send(p2Entitlements, activeGen, p); e != nil {
				return e
			}
			c.publishedEntitlements(activeGen)
			awaitingSelection = true
			if cancelGeneration != nil {
				cancelGeneration()
				cancelGeneration = nil
			}
			events = nil
			result = nil
		case cr := <-consumeCh:
			consumeCh = nil
			if cancelling {
				if err := cancelCleanup(activeGen, offer.artifact); err != nil {
					return err
				}
				offer = nil
				continue
			}
			if cr.err != nil {
				return cr.err
			}
			if !c.admitPipeWrite(pipe, activeGen) {
				return context.Canceled
			}
			if e := w.sendBy(cr.ack.kind, cr.ack.generation, cr.ack.payload, cr.deadline); e != nil {
				return e
			}
			consumed = true
		}
	}
}
func minDeadline(a, b time.Time) time.Time {
	if b.Before(a) {
		return b
	}
	return a
}

// v2ResultMode maps the DEVICE_AUTH request mode to the typed DEVICE_ENTITLEMENTS
// result mode: interactive (1) -> browser_flow_completed (2), remembered (2) ->
// existing_device_session (1). The provider must not echo the request mode.
func v2ResultMode(requestMode byte) byte {
	switch requestMode {
	case 1:
		return 2
	case 2:
		return 1
	}
	return 0
}

// offerCutoff is the earliest monotonic cutoff shared by consume, ACK
// acceptance and launch: the signed deadline, the TTL anchor and the host
// deadline.
func offerCutoff(r Ready, host uint64) uint64 {
	return min(r.MonotonicDeadlineMS, r.PublicationAnchorMS+uint64(r.ValidFor/time.Millisecond), host)
}

// pipeV2Ticker reads the monotonic base of Sample without a trusted UTC read.
type pipeV2Ticker interface{ Tick() uint64 }

// lateTick is the tick for judging a cutoff. Sample takes its tick before the
// UTC read: right for binding a cutoff, stale for judging one. Reading the
// tick again costs no second trust snapshot, so cleanup deadlines keep theirs.
func lateTick(clock PipeV2Clock, sampled uint64) uint64 {
	if ticker, ok := clock.(pipeV2Ticker); ok {
		return max(sampled, ticker.Tick())
	}
	return sampled
}

func validOfferAt(r Ready, clock PipeV2Clock, host uint64) bool {
	if clock == nil {
		return false
	}
	utc, mono, _, err := clock.Sample()
	if err != nil || utc.IsZero() || !utc.Before(time.UnixMilli(int64(r.SignedExpiryUnixMS))) {
		return false
	}
	return lateTick(clock, mono) < offerCutoff(r, host)
}
