package provisioner

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"time"
)

const (
	pipeHeader       = 24
	pipePayload      = 1091
	pipeWriteTimeout = 2 * time.Second
	pipeIdleTimeout  = 2 * time.Minute
	pHello           = 0x0001
	pSignIn          = 0x0002
	pSelect          = 0x0003
	pCancel          = 0x0004
	pOutcome         = 0x0005
	pShutdown        = 0x0006
	pHelloAck        = 0x8001
	pState           = 0x8002
	pEntitlements    = 0x8003
	pProgress        = 0x8004
	pError           = 0x8005
	pReady           = 0x8006
	pCancelled       = 0x8007
)

type pipeFault string

func (e pipeFault) Error() string { return string(e) }

type pipeFrame struct {
	minor           byte
	kind            uint16
	seq, generation uint32
	payload         []byte
}

func readControllerFrame(r io.Reader) (pipeFrame, error) {
	var h [pipeHeader]byte
	if n, err := io.ReadFull(r, h[:]); err != nil {
		if n == 0 && errors.Is(err, io.EOF) {
			return pipeFrame{}, io.EOF
		}
		return pipeFrame{}, pipeFault("truncated_header")
	}
	if string(h[:4]) != "MTSP" {
		return pipeFrame{}, pipeFault("bad_magic")
	}
	if h[4] != 1 {
		return pipeFrame{}, pipeFault("unsupported_major")
	}
	if binary.LittleEndian.Uint32(h[8:12]) != 0 {
		return pipeFrame{}, pipeFault("reserved_nonzero")
	}
	f := pipeFrame{minor: h[5], kind: binary.LittleEndian.Uint16(h[6:8]), seq: binary.LittleEndian.Uint32(h[12:16]),
		generation: binary.LittleEndian.Uint32(h[16:20])}
	if f.seq == 0 {
		return pipeFrame{}, pipeFault("bad_sequence")
	}
	n := binary.LittleEndian.Uint32(h[20:24])
	if n > pipePayload {
		return pipeFrame{}, pipeFault("payload_too_large")
	}
	if f.kind >= pHelloAck && f.kind <= pCancelled {
		return pipeFrame{}, pipeFault("wrong_direction")
	}
	if f.kind < pHello || f.kind > pShutdown {
		return pipeFrame{}, pipeFault("unknown_type")
	}
	if (f.generation == 0) != (f.kind == pHello || f.kind == pShutdown) {
		return pipeFrame{}, pipeFault("bad_generation")
	}
	var minLen, maxLen uint32
	switch f.kind {
	case pHello, pSelect, pOutcome:
		minLen, maxLen = 4, 4
	case pSignIn:
		minLen, maxLen = 5, pipePayload
	}
	if n > maxLen {
		return pipeFrame{}, pipeFault("payload_too_large")
	}
	if n < minLen {
		return pipeFrame{}, pipeFault("bad_length")
	}
	f.payload = make([]byte, n)
	if _, err := io.ReadFull(r, f.payload); err != nil {
		wipe(f.payload)
		return pipeFrame{}, pipeFault("truncated_payload")
	}
	return f, nil
}

func validateControllerPayload(f pipeFrame) error {
	switch f.kind {
	case pSignIn:
		p := f.payload
		userLen := int(p[0])
		if userLen < 1 || userLen > 64 {
			return pipeFault("invalid_field")
		}
		if len(p) < 3+userLen {
			return pipeFault("bad_length")
		}
		passLen := int(binary.LittleEndian.Uint16(p[1+userLen : 3+userLen]))
		if passLen < 1 || passLen > 1024 {
			return pipeFault("invalid_field")
		}
		if len(p) != 3+userLen+passLen {
			return pipeFault("bad_length")
		}
		if _, _, err := splitV1Credentials(p); err != nil {
			return pipeFault("invalid_field")
		}
	case pSelect, pOutcome:
		if f.payload[1] != 0 || f.payload[2] != 0 || f.payload[3] != 0 {
			return pipeFault("reserved_nonzero")
		}
		if f.payload[0] < 1 || f.payload[0] > 3 {
			return pipeFault("invalid_field")
		}
	}
	return nil
}

type pipeInput struct {
	frame pipeFrame
	err   error
}

type pipeWriter struct {
	conn net.Conn
	seq  uint32
}

func (w *pipeWriter) send(kind uint16, generation uint32, payload []byte) error {
	if w.seq == ^uint32(0) {
		return pipeFault("bad_sequence")
	}
	w.seq++
	var frame [pipeHeader + 72]byte
	copy(frame[:4], "MTSP")
	frame[4] = 1
	binary.LittleEndian.PutUint16(frame[6:8], kind)
	binary.LittleEndian.PutUint32(frame[12:16], w.seq)
	binary.LittleEndian.PutUint32(frame[16:20], generation)
	binary.LittleEndian.PutUint32(frame[20:24], uint32(len(payload)))
	copy(frame[24:], payload)
	if err := w.conn.SetWriteDeadline(time.Now().Add(pipeWriteTimeout)); err != nil {
		return err
	}
	n, err := w.conn.Write(frame[:pipeHeader+len(payload)])
	if err == nil && n != pipeHeader+len(payload) {
		return io.ErrShortWrite
	}
	return err
}

type pipeOperation struct {
	generation uint32
	events     *Events
	result     chan pipeResult
	cancel     context.CancelFunc
	discard    bool
	progress   int
}

type pipeResult struct {
	artifact *StagedArtifact
	channels []Channel
	err      error
}

// ServePipeV1Fixture runs the frozen provider binding on an already-owned,
// private duplex fixture stream. It does not discover a peer or spawn a
// helper. Device credentials are intentionally absent from this v1.0 path.
func ServePipeV1Fixture(ctx context.Context, conn net.Conn, c *Coordinator) error {
	if c == nil || conn == nil || ctx == nil {
		return pipeFault("invalid_field")
	}
	http, ok := c.service.(*HTTPClient)
	if !ok {
		return pipeFault("fixture_http_required")
	}
	// V1 carries password credentials. Reject an enrolled V2 transport before
	// starting the stream reader or wiring the password adapter, so a mistaken
	// fixture selection cannot issue /v1/sessions to the V2 origin.
	if http.useV2 {
		return pipeFault("fixture_http_required")
	}
	if _, enrolledV2 := c.auth.(*HTTPV2Authenticator); enrolledV2 {
		return pipeFault("fixture_http_required")
	}
	return servePipeV1(ctx, conn, c, http.authenticateV1)
}

func servePipeV1(parent context.Context, conn net.Conn, c *Coordinator, signIn authFunc) (err error) {
	ctx, stop := context.WithCancel(parent)
	input := make(chan pipeInput)
	readerDone := make(chan struct{})
	go func() {
		defer close(readerDone)
		for {
			if err := conn.SetReadDeadline(time.Now().Add(pipeIdleTimeout)); err != nil {
				select {
				case input <- pipeInput{err: err}:
				case <-ctx.Done():
				}
				return
			}
			f, err := readControllerFrame(conn)
			if err == nil {
				err = validateControllerPayload(f)
				if err != nil {
					wipe(f.payload)
				}
			}
			select {
			case input <- pipeInput{f, err}:
			case <-ctx.Done():
				wipe(f.payload)
				return
			}
			if err != nil {
				return
			}
		}
	}()
	var active *pipeOperation
	var staged *StagedArtifact
	defer func() {
		stop()
		err = errors.Join(err, conn.Close())
		<-readerDone
		bounded, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		if active != nil {
			active.cancel()
			if cleanupErr := c.Close(bounded); cleanupErr != nil {
				err = errors.Join(err, cleanupErr)
				return
			}
		}
		err = errors.Join(err, c.Close(bounded))
	}()

	w := pipeWriter{conn: conn}
	var sequence, last, readyGeneration uint32
	var entitlements []Channel
	for {
		var results <-chan pipeResult
		var events <-chan Event
		if active != nil {
			results = active.result
			events = active.events.Receive()
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case in := <-input:
			if in.err != nil {
				if errors.Is(in.err, io.EOF) && (active != nil || staged != nil) {
					return pipeFault("provider_lost")
				}
				if errors.Is(in.err, io.EOF) {
					return nil
				}
				return in.err
			}
			f := in.frame
			if sequence == ^uint32(0) || f.seq != sequence+1 {
				wipe(f.payload)
				return pipeFault("bad_sequence")
			}
			sequence = f.seq
			if sequence == 1 {
				wipe(f.payload)
				if f.kind != pHello {
					return pipeFault("handshake_required")
				}
				if err := w.send(pHelloAck, 0, make([]byte, 8)); err != nil {
					return err
				}
				continue
			}
			if f.minor != 0 {
				wipe(f.payload)
				return pipeFault("unexpected_minor")
			}
			switch f.kind {
			case pSignIn, pSelect:
				if f.generation <= last {
					wipe(f.payload)
					return pipeFault("bad_generation")
				}
				if active != nil || staged != nil {
					wipe(f.payload)
					return pipeFault("unexpected_type")
				}
				opCtx, cancel := context.WithCancel(ctx)
				op := &pipeOperation{generation: f.generation, events: NewEvents(), result: make(chan pipeResult, 1), cancel: cancel}
				last, active = f.generation, op
				if f.kind == pSignIn {
					entitlements = nil
					go func() {
						channels, err := c.authenticate(opCtx, f.generation, f.payload, signIn, nil, op.events, nil)
						op.result <- pipeResult{channels: channels, err: err}
					}()
				} else {
					ch := []Channel{"", Stable, Beta, Dev}[f.payload[0]]
					if !containsChannel(entitlements, ch) {
						wipe(f.payload)
						cancel()
						return pipeFault("unexpected_type")
					}
					entitlements = nil
					wipe(f.payload)
					go func() {
						artifact, err := c.Provision(opCtx, f.generation, ch, "", op.events)
						op.result <- pipeResult{artifact: artifact, err: err}
					}()
				}
			case pCancel:
				switch {
				case f.generation > last:
					return pipeFault("bad_generation")
				case active != nil && f.generation == active.generation:
					active.discard = true
					active.cancel()
				case staged != nil && f.generation == readyGeneration:
					if err := staged.Close(); err != nil {
						return err
					}
					staged = nil
				}
			case pOutcome:
				outcome := f.payload[0]
				wipe(f.payload)
				if staged == nil || f.generation != readyGeneration || outcome == 1 {
					return pipeFault("unexpected_type")
				}
				if err := staged.Close(); err != nil {
					return err
				}
				staged = nil
			case pShutdown:
				return nil
			default:
				wipe(f.payload)
				return pipeFault("unexpected_type")
			}
		case event := <-events:
			if !active.discard {
				if err := w.intermediate(active, event); err != nil {
					return err
				}
			}
		case result := <-results:
			op := active
			op.cancel()
			if op.discard {
				if err := c.settleCancellation(ctx, op.generation, result.artifact); err != nil {
					return err
				}
				var cleanup *CleanupFailure
				if errors.As(result.err, &cleanup) {
					return cleanup
				}
				if err := w.send(pCancelled, op.generation, nil); err != nil {
					return err
				}
			} else {
			drain:
				for {
					select {
					case event := <-op.events.Receive():
						if err := w.intermediate(op, event); err != nil {
							return err
						}
					default:
						break drain
					}
				}
				switch {
				case result.err != nil:
					if err := w.fail(op.generation, result.err); err != nil {
						return err
					}
				case result.artifact != nil:
					staged, readyGeneration = result.artifact, op.generation
					ready, claimErr := staged.Claim(ctx)
					if claimErr != nil {
						return claimErr
					}
					if err := w.send(pReady, op.generation, encodeReady(ready)); err != nil {
						return err
					}
				default:
					entitlements = result.channels
					p := []byte{byte(len(entitlements))}
					for _, ch := range entitlements {
						p = append(p, channelID(ch))
					}
					if err := w.send(pEntitlements, op.generation, p); err != nil {
						return err
					}
				}
			}
			active = nil
		}
	}
}

func containsChannel(list []Channel, want Channel) bool {
	for _, ch := range list {
		if ch == want {
			return true
		}
	}
	return false
}

func channelID(ch Channel) byte {
	switch ch {
	case Stable:
		return 1
	case Beta:
		return 2
	case Dev:
		return 3
	}
	return 0
}

func (w *pipeWriter) intermediate(op *pipeOperation, e Event) error {
	stage := byte(e.Stage)
	switch e.Kind {
	case EventState:
		return w.send(pState, op.generation, []byte{stage, 0, 0, 0})
	case EventProgress:
		if op.progress >= 1000 {
			return nil
		}
		op.progress++
		var p [24]byte
		p[0] = stage
		binary.LittleEndian.PutUint64(p[8:16], e.Done)
		binary.LittleEndian.PutUint64(p[16:24], e.Total)
		return w.send(pProgress, op.generation, p[:])
	}
	return nil
}

func (w *pipeWriter) fail(generation uint32, err error) error {
	var cleanup *CleanupFailure
	f := classify(StageAuthenticate, err)
	if errors.As(err, &cleanup) {
		f = failure(StageVerifyArtifact, CodeStaging, nil)
	} else {
		var known *Failure
		if errors.As(err, &known) {
			f = known
		}
	}
	var p [24]byte
	binary.LittleEndian.PutUint16(p[:2], uint16(f.Code))
	if retryable(f.Code) {
		p[2] = 1
	}
	p[3] = byte(f.Stage)
	return w.send(pError, generation, p[:])
}

func encodeReady(r Ready) []byte {
	var p [72]byte
	binary.LittleEndian.PutUint32(p[:4], r.ProfileID)
	p[4] = channelID(r.Channel)
	binary.LittleEndian.PutUint64(p[8:16], r.Size)
	copy(p[16:48], r.SHA256[:])
	copy(p[48:64], r.Nonce[:])
	binary.LittleEndian.PutUint32(p[64:68], uint32(r.ValidFor/time.Millisecond))
	return p[:]
}

// DecodePipeV1ControllerFrame validates one owned fixture frame without
// returning its credential payload. The live reader validates before reading
// any bytes beyond the fixed header.
func DecodePipeV1ControllerFrame(raw []byte) error {
	r := bytes.NewReader(raw)
	f, err := readControllerFrame(r)
	defer wipe(f.payload)
	if err == nil && r.Len() != 0 {
		return pipeFault("trailing_bytes")
	}
	if errors.Is(err, io.EOF) {
		return pipeFault("truncated_header")
	}
	if err != nil {
		return err
	}
	return validateControllerPayload(f)
}
