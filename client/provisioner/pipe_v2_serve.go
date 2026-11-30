package provisioner

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"net"
	"time"
)

// V2Readiness is the host's local Runtime V1 readiness correlation hook; it is
// a fixture seam until the approved Windows launch boundary exists.
type V2Readiness interface{ CorrelatedReady(uint32, [16]byte) bool }
type V2Authenticator func(context.Context, byte, bool) (Session, []Channel, error)
type v2Input struct {
	frame pipeV2Frame
	err   error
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
type v2Writer struct {
	conn net.Conn
	seq  uint32
	// genFrames points at the shared combined per-generation frame budget;
	// generation selects which generation the budget currently accounts for.
	// HELLO_ACK and other generation-0 frames never count against it.
	genFrames  *uint32
	generation uint32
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
	return nil
}

// countFrame charges one egress frame against the active generation's combined
// budget and faults on overflow. Generation-0 control frames are not counted.
func (w *v2Writer) countFrame(g uint32) error {
	return chargeFrame(w.genFrames, w.generation, g)
}

// chargeFrame bills one ingress or egress frame of generation g against the
// active generation's combined budget and faults on overflow. A nil counter,
// a generation-0 control frame, or a frame for another generation is not billed.
func chargeFrame(frames *uint32, generation, g uint32) error {
	if frames == nil || g == 0 || g != generation {
		return nil
	}
	*frames = *frames + 1
	if *frames > pipeV2MaxFramesPerGeneration {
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
func ServePipeV2Fixture(parent context.Context, conn net.Conn, c *Coordinator, auth V2Authenticator, clock PipeV2Clock, custody V2Custody, readiness V2Readiness) error {
	if parent == nil || conn == nil || c == nil || auth == nil || clock == nil {
		return pipeFault("invalid_field")
	}
	utc, mono, host, err := clock.Sample()
	if err != nil || utc.IsZero() || host <= mono || host-mono > uint64(MaxAttempt/time.Millisecond) {
		return failure(StageAuthenticate, CodeInvalidInput, err)
	}
	hostDeadline := time.Now().Add(time.Duration(host-mono) * time.Millisecond)
	ctx, stopDeadline := context.WithDeadline(parent, hostDeadline)
	ctx, stop := context.WithCancel(ctx)
	input := make(chan v2Input, 1)
	readerDone := make(chan struct{})
	var consumeCh <-chan v2ConsumeResult
	var consumeDone chan struct{}
	var cancelGeneration context.CancelFunc
	go func() {
		defer close(readerDone)
		for {
			if e := conn.SetReadDeadline(time.Now().Add(pipeIdleTimeout)); e != nil {
				select {
				case input <- v2Input{err: e}:
				case <-ctx.Done():
				}
				return
			}
			f, e := readPipeV2Frame(conn, true)
			select {
			case input <- v2Input{frame: f, err: e}:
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
		stop()
		stopDeadline()
		_ = conn.Close()
		<-readerDone
		// All exits, including EOF, SHUTDOWN, protocol faults and the host
		// cutoff, retire the callback before stage cleanup can run in Close.
		if consumeCh != nil {
			retireBy := time.Now().Add(2 * time.Second)
			if hostDeadline.Before(retireBy) {
				retireBy = hostDeadline
			}
			timer := time.NewTimer(max(0, time.Until(retireBy)))
			select {
			case <-consumeCh:
				c.retireConsume(consumeDone)
			case <-timer.C:
				c.quarantine()
			}
			if !timer.Stop() {
				select {
				case <-timer.C:
				default:
				}
			}
		}
		cc, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		_ = c.Close(cc)
		cancel()
	}()
	var random [8]byte
	if _, e := rand.Read(random[:]); e != nil {
		return e
	}
	connection := binary.LittleEndian.Uint64(random[:])
	if connection == 0 {
		connection = 1
	}
	var genFrames uint32
	w := v2Writer{conn: conn, genFrames: &genFrames}
	var inSeq, lastGen, activeGen uint32
	var cancelOp context.CancelFunc
	var generationCtx context.Context
	var events *Events
	var result <-chan v2Result
	var offer *pendingOffer
	var authMode byte
	var consumed, cancelling, cancelled bool
	var cancelDeadline time.Time
	var cancelTimer *time.Timer
	var cancelCh <-chan time.Time
	var sessionExpired bool
	// The coordinator owns the authenticator and its cleanup capability. This
	// prevents a caller from accidentally omitting cleanup for persisted V2
	// credentials while keeping fixture-only callbacks non-persistent.
	var authCleaner AuthenticationCommitCleaner
	if c.auth != nil {
		authCleaner, _ = c.auth.(AuthenticationCommitCleaner)
	}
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
		cc, cancel := context.WithDeadline(context.Background(), cancelDeadline)
		defer cancel()
		cleanup := make(chan error, 1)
		go func() { cleanup <- c.settleCancellation(cc, gen, artifact) }()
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
		cancelled = true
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
		sessionExpired = false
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
			// A consume callback may still own the staged bytes. Quarantine that
			// custody and fail closed instead of settling or acknowledging early.
			cancelCh = nil
			if consumeCh != nil {
				c.quarantine()
				return failure(StageCancelled, CodeStaging, errors.New("consume custody did not quiesce"))
			}
			if err := cancelCleanup(activeGen, nil); err != nil {
				return err
			}
			offer = nil
		case in := <-input:
			if in.err != nil {
				wipe(in.frame.payload)
				if in.err == io.EOF && activeGen == 0 {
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
			if f.generation != 0 && f.generation < lastGen {
				wipe(f.payload)
				continue
			}
			// Charge the ingress frame against the active generation's combined
			// budget; the frame that opens a new generation resets and counts
			// itself inside its case below.
			if err := chargeFrame(&genFrames, activeGen, f.generation); err != nil {
				wipe(f.payload)
				return err
			}
			switch f.kind {
			case p2DeviceAuth:
				if activeGen != 0 || offer != nil || f.generation <= lastGen {
					return pipeFault("bad_generation")
				}
				mode, remember := f.payload[0], f.payload[1] != 0
				wipe(f.payload)
				authMode = mode
				cancelled = false
				sessionExpired = false
				lastGen, activeGen = f.generation, f.generation
				genFrames, w.generation = 1, f.generation
				opctx, cancel := context.WithCancel(ctx)
				cancelOp = cancel
				generationCtx, cancelGeneration = newPipeGenerationContext(ctx)
				events = NewEvents()
				ev := events
				ch := make(chan v2Result, 1)
				result = ch
				go func(g uint32) {
					chs, e := c.authenticate(opctx, g, []byte{mode, byteBool(remember)}, func(call context.Context, _ DeviceCredential) (Session, []Channel, error) {
						return auth(call, mode, remember)
					}, authCleaner, ev)
					ch <- v2Result{channels: chs, err: e}
				}(f.generation)
			case p2Select:
				if activeGen != 0 || offer != nil || f.generation <= lastGen {
					return pipeFault("bad_generation")
				}
				channel := []Channel{"", Stable, Beta, Dev}[f.payload[0]]
				wipe(f.payload)
				cancelled = false
				sessionExpired = false
				lastGen, activeGen = f.generation, f.generation
				genFrames, w.generation = 1, f.generation
				opctx, cancel := context.WithCancel(ctx)
				cancelOp = cancel
				generationCtx, cancelGeneration = newPipeGenerationContext(ctx)
				events = NewEvents()
				ev := events
				ch := make(chan v2Result, 1)
				result = ch
				go func(g uint32) { a, e := c.ProvisionV2(opctx, g, channel, "", ev); ch <- v2Result{artifact: a, err: e} }(f.generation)
			case p2Cancel:
				wipe(f.payload)
				if f.generation != activeGen || activeGen == 0 || cancelled {
					continue
				}
				if !cancelling {
					cancelling = true
					// Bound cancellation cleanup and its ACK by the original
					// host cutoff, never a later sample that could extend it.
					cancelDeadline = time.Now().Add(2 * time.Second)
					if cancelDeadline.After(hostDeadline) {
						cancelDeadline = hostDeadline
					}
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
					if consumeCh == nil {
						if err := cancelCleanup(f.generation, offer.artifact); err != nil {
							return err
						}
						offer = nil
					}
				case result == nil && sessionExpired:
					// A protected 302 already reported and kept CANCEL admission
					// open; settle the coordinator's custody and ACK once.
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
				done := make(chan struct{})
				if err := c.registerConsume(done); err != nil {
					return err
				}
				consumeDone = done
				consumeCh = ch
				go func() {
					defer close(done)
					ack, deadline, e := o.consume(generationCtx, connection, g, nonce, clock, custody, seq)
					wipe(nonce)
					ch <- v2ConsumeResult{ack: ack, deadline: deadline, err: e}
				}()
			case p2Outcome:
				outcome := f.payload[0]
				wipe(f.payload)
				if offer == nil || !consumed || f.generation != activeGen {
					return pipeFault("unexpected_type")
				}
				if outcome == 1 && (readiness == nil || !readiness.CorrelatedReady(f.generation, offer.ready.Nonce)) {
					return pipeFault("unexpected_type")
				}
				if !validOfferAt(offer.ready, clock, offer.host) {
					return failure(StageVerifyArtifact, CodeMetadataExpired, nil)
				}
				if e := offer.artifact.Close(); e != nil {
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
				if f != nil && f.Code == CodeSessionExpired {
					// A protected 302 keeps CANCEL admission open so a matching
					// CANCEL can still trigger cleanup and a single CANCELLED.
					sessionExpired = true
					continue
				}
				if f != nil && f.refreshClearPending {
					// Failed ambiguous refresh retirement keeps admission fenced until
					// CANCEL settlement proves the owning store was cleared.
					sessionExpired = true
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
					_ = offer.cancel()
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
			if e := w.send(p2Entitlements, activeGen, p); e != nil {
				return e
			}
			activeGen = 0
			if cancelGeneration != nil {
				cancelGeneration()
				cancelGeneration = nil
			}
			events = nil
			result = nil
		case cr := <-consumeCh:
			consumeCh = nil
			c.retireConsume(consumeDone)
			consumeDone = nil
			if cancelling {
				if err := cancelCleanup(activeGen, offer.artifact); err != nil {
					return err
				}
				offer = nil
				continue
			}
			if cr.err != nil {
				if cancelling || cancelled {
					// Cancellation won while custody was in flight: quarantine
					// the failed consume and keep the cancellation settlement.
					continue
				}
				return cr.err
			}
			if cancelling || cancelled {
				// The consume completed but CANCEL already entered: discard the
				// ACK so a superseded offer can never authorize launch.
				continue
			}
			deadline := cr.deadline
			if deadline.After(hostDeadline) {
				deadline = hostDeadline
			}
			if e := w.sendBy(cr.ack.kind, cr.ack.generation, cr.ack.payload, deadline); e != nil {
				return e
			}
			consumed = true
		}
	}
}
func byteBool(v bool) byte {
	if v {
		return 1
	}
	return 0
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

func validOfferAt(r Ready, clock PipeV2Clock, host uint64) bool {
	if clock == nil {
		return false
	}
	utc, mono, _, err := clock.Sample()
	if err != nil || utc.IsZero() || !utc.Before(time.UnixMilli(int64(r.SignedExpiryUnixMS))) {
		return false
	}
	return mono < offerCutoff(r, host)
}
