package provisioner

import (
	"context"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"sync"
	"time"
)

const (
	pipeV2Major      = 2
	pipeV2Minor      = 0
	pipeV2Header     = 24
	pipeV2MaxPayload = 96
	// pipeV2MaxFramesPerGeneration bounds the combined ingress and egress
	// frames of a single generation; exceeding it faults the connection.
	pipeV2MaxFramesPerGeneration = 1024
	p2Hello                      = 0x0001
	p2Select                     = 0x0003
	p2Cancel                     = 0x0004
	p2Outcome                    = 0x0005
	p2Shutdown                   = 0x0006
	p2DeviceAuth                 = 0x0007
	p2ConsumeReady               = 0x0008
	p2HelloAck                   = 0x8001
	p2State                      = 0x8002
	p2Progress                   = 0x8004
	p2Error                      = 0x8005
	p2ArtifactReady              = 0x8006
	p2Cancelled                  = 0x8007
	p2Entitlements               = 0x8008
	p2ReadyConsumed              = 0x8009
)

type pipeV2Frame struct {
	kind            uint16
	seq, generation uint32
	payload         []byte
}

func readPipeV2Frame(r io.Reader, controller bool) (pipeV2Frame, error) {
	var h [pipeV2Header]byte
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return pipeV2Frame{}, err
	}
	if string(h[:4]) != "MTSP" {
		return pipeV2Frame{}, pipeFault("bad_magic")
	}
	if h[4] != pipeV2Major {
		return pipeV2Frame{}, pipeFault("unsupported_major")
	}
	if h[5] != pipeV2Minor {
		return pipeV2Frame{}, pipeFault("unsupported_minor")
	}
	if binary.LittleEndian.Uint16(h[8:10]) != 0 || binary.LittleEndian.Uint16(h[10:12]) != 0 {
		return pipeV2Frame{}, pipeFault("reserved_nonzero")
	}
	f := pipeV2Frame{kind: binary.LittleEndian.Uint16(h[6:8]), seq: binary.LittleEndian.Uint32(h[12:16]), generation: binary.LittleEndian.Uint32(h[16:20])}
	if f.seq == 0 {
		return pipeV2Frame{}, pipeFault("bad_sequence")
	}
	n := binary.LittleEndian.Uint32(h[20:24])
	if n > pipeV2MaxPayload {
		return pipeV2Frame{}, pipeFault("payload_too_large")
	}
	if controller && f.kind >= 0x8000 || !controller && f.kind < 0x8000 {
		return pipeV2Frame{}, pipeFault("wrong_direction")
	}
	if !validPipeV2Type(f.kind) {
		return pipeV2Frame{}, pipeFault("unknown_type")
	}
	if (f.generation == 0) != (f.kind == p2Hello || f.kind == p2Shutdown || f.kind == p2HelloAck) {
		return pipeV2Frame{}, pipeFault("bad_generation")
	}
	if !validPipeV2Length(f.kind, n) {
		return pipeV2Frame{}, pipeFault("bad_length")
	}
	f.payload = make([]byte, n)
	if _, err := io.ReadFull(r, f.payload); err != nil {
		wipe(f.payload)
		return pipeV2Frame{}, pipeFault("truncated_payload")
	}
	if err := validatePipeV2Payload(f); err != nil {
		wipe(f.payload)
		return pipeV2Frame{}, err
	}
	return f, nil
}

func validPipeV2Type(t uint16) bool {
	switch t {
	case p2Hello, p2Select, p2Cancel, p2Outcome, p2Shutdown, p2DeviceAuth, p2ConsumeReady, p2HelloAck, p2State, p2Progress, p2Error, p2ArtifactReady, p2Cancelled, p2Entitlements, p2ReadyConsumed:
		return true
	}
	return false
}
func validPipeV2Length(t uint16, n uint32) bool {
	switch t {
	case p2Hello, p2Select, p2DeviceAuth:
		return n == 4
	case p2Cancel, p2Shutdown, p2Cancelled:
		return n == 0
	case p2Outcome:
		return n == 4
	case p2ConsumeReady, p2ReadyConsumed:
		return n == 16
	case p2HelloAck:
		return n == 8
	case p2State:
		return n == 4
	case p2Progress:
		return n == 24
	case p2Error:
		return n == 24
	case p2ArtifactReady:
		return n == 96
	case p2Entitlements:
		return n >= 2 && n <= 5
	}
	return false
}
func validatePipeV2Payload(f pipeV2Frame) error {
	p := f.payload
	switch f.kind {
	case p2Hello:
		if binary.LittleEndian.Uint32(p) != 0 {
			return pipeFault("reserved_nonzero")
		}
	case p2Select:
		if p[0] < 1 || p[0] > 3 || p[1] != 0 || p[2] != 0 || p[3] != 0 {
			return pipeFault("invalid_field")
		}
	case p2DeviceAuth:
		if (p[0] != 1 && p[0] != 2) || p[1] > 1 || p[2] != 0 || p[3] != 0 || p[0] == 2 && p[1] != 0 {
			return pipeFault("invalid_field")
		}
	case p2Outcome:
		if p[0] < 1 || p[0] > 3 || p[1] != 0 || p[2] != 0 || p[3] != 0 {
			return pipeFault("invalid_field")
		}
	case p2ConsumeReady:
		if allZero(p) {
			return pipeFault("invalid_field")
		}
	case p2HelloAck:
		if p[0] != 0 || p[1] != 0 || p[2] != 0 || p[3] != 0 || binary.LittleEndian.Uint32(p[4:]) != 0 {
			return pipeFault("invalid_field")
		}
	case p2State:
		if p[0] < 4 || p[0] > 6 || p[1] != 0 || p[2] != 0 || p[3] != 0 {
			return pipeFault("invalid_field")
		}
	case p2Progress:
		if p[0] < 4 || p[0] > 6 || !allZero(p[1:8]) {
			return pipeFault("invalid_field")
		}
		done, total := binary.LittleEndian.Uint64(p[8:16]), binary.LittleEndian.Uint64(p[16:24])
		if total != 0 && done > total {
			return pipeFault("invalid_field")
		}
	case p2Error:
		if p[3] != 2 && p[3] != 4 && p[3] != 5 && p[3] != 6 && p[3] != 9 && p[3] != 11 && p[3] != 12 || !allZero(p[4:8]) {
			return pipeFault("invalid_field")
		}
	case p2ArtifactReady:
		if binary.LittleEndian.Uint32(p) != 1 || p[4] < 1 || p[4] > 3 || !allZero(p[5:8]) {
			return pipeFault("invalid_field")
		}
		size := binary.LittleEndian.Uint64(p[8:16])
		ttl := binary.LittleEndian.Uint32(p[64:68])
		expiry := binary.LittleEndian.Uint64(p[72:80])
		deadline := binary.LittleEndian.Uint64(p[80:88])
		anchor := binary.LittleEndian.Uint64(p[88:96])
		if size < 1 || size > MaxArtifactBytes || allZero(p[16:48]) || allZero(p[48:64]) || ttl < 1 || ttl > 60000 || !allZero(p[68:72]) || expiry < 1 || expiry > 253402300799999 || deadline <= anchor || math.MaxUint64-anchor < uint64(ttl) {
			return pipeFault("invalid_field")
		}
	case p2Entitlements:
		if p[0] < 1 || p[0] > 2 || p[1] > 3 || len(p) != 2+int(p[1]) {
			return pipeFault("invalid_field")
		}
		last := byte(0)
		for _, v := range p[2:] {
			if v < 1 || v > 3 || v <= last {
				return pipeFault("invalid_field")
			}
			last = v
		}
	case p2ReadyConsumed:
		if allZero(p) {
			return pipeFault("invalid_field")
		}
	}
	return nil
}
func allZero(p []byte) bool {
	for _, v := range p {
		if v != 0 {
			return false
		}
	}
	return true
}

func encodePipeV2Frame(f pipeV2Frame) ([]byte, error) {
	if !validPipeV2Type(f.kind) || f.seq == 0 || len(f.payload) > pipeV2MaxPayload {
		return nil, pipeFault("invalid_field")
	}
	if !validPipeV2Length(f.kind, uint32(len(f.payload))) {
		return nil, pipeFault("bad_length")
	}
	if err := validatePipeV2Payload(f); err != nil {
		return nil, err
	}
	out := make([]byte, pipeV2Header+len(f.payload))
	copy(out[:4], "MTSP")
	out[4] = pipeV2Major
	out[5] = pipeV2Minor
	binary.LittleEndian.PutUint16(out[6:8], f.kind)
	binary.LittleEndian.PutUint32(out[12:16], f.seq)
	binary.LittleEndian.PutUint32(out[16:20], f.generation)
	binary.LittleEndian.PutUint32(out[20:24], uint32(len(f.payload)))
	copy(out[24:], f.payload)
	return out, nil
}

// PipeV2Clock is the authenticated inherited pair timebase. Implementations
// must return trusted UTC adjacent to boot-relative monotonic milliseconds.
// Sample takes its tick before the UTC read, which is right for binding a
// cutoff and stale for judging one; Tick reads the same base afresh without a
// second trust snapshot.
type PipeV2Clock interface {
	Sample() (trustedUTC time.Time, monotonicMS uint64, hostDeadlineMS uint64, err error)
	Tick() uint64
}

func bindPipeV2Expiry(expiry, utc time.Time, mono, host uint64) (Ready, error) {
	if utc.IsZero() || !utc.Before(expiry) || host <= mono {
		return Ready{}, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	remaining := expiry.Sub(utc).Truncate(time.Millisecond)
	if remaining < time.Millisecond {
		return Ready{}, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	ms := uint64(remaining / time.Millisecond)
	if math.MaxUint64-mono < ms {
		return Ready{}, failure(StageVerifyArtifact, CodeMetadataInvalid, nil)
	}
	deadline := mono + ms
	ttl := min(uint64(HandoffLifetime/time.Millisecond), ms)
	if deadline <= mono || math.MaxUint64-mono < ttl || min(deadline, mono+ttl, host) <= mono {
		return Ready{}, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	return Ready{SignedExpiryUnixMS: uint64(expiry.UnixMilli()), MonotonicDeadlineMS: deadline, PublicationAnchorMS: mono, ValidFor: time.Duration(ttl) * time.Millisecond}, nil
}

func encodePipeV2Ready(r Ready) ([]byte, error) {
	if !r.Valid() || r.SignedExpiryUnixMS == 0 || r.MonotonicDeadlineMS <= r.PublicationAnchorMS || r.ValidFor < time.Millisecond || r.ValidFor > HandoffLifetime {
		return nil, errors.New("invalid pending offer")
	}
	p := make([]byte, 96)
	binary.LittleEndian.PutUint32(p, r.ProfileID)
	p[4] = channelID(r.Channel)
	binary.LittleEndian.PutUint64(p[8:], r.Size)
	copy(p[16:48], r.SHA256[:])
	copy(p[48:64], r.Nonce[:])
	binary.LittleEndian.PutUint32(p[64:], uint32(r.ValidFor/time.Millisecond))
	binary.LittleEndian.PutUint64(p[72:], r.SignedExpiryUnixMS)
	binary.LittleEndian.PutUint64(p[80:], r.MonotonicDeadlineMS)
	binary.LittleEndian.PutUint64(p[88:], r.PublicationAnchorMS)
	return p, nil
}

// V2Custody confirms continuous lease and staging custody for this exact
// descriptor before the provider emits READY_CONSUMED. The context carries the
// offer's remaining-validity deadline so a stalled confirmation cannot hold
// the connection past expiry.
type V2Custody interface {
	Confirm(context.Context, *StagedArtifact, Ready) error
}

// V2TransferCustody is implemented by the owned Windows helper. The actor
// supplies the generation that actually consumed the offer, then calls
// RelinquishTransfer only after a correlated STARTED outcome. This is an
// internal ownership handoff; it does not add fields to the frozen wire.
type V2TransferCustody interface {
	ConfirmTransfer(context.Context, uint32, *StagedArtifact, Ready) error
	RelinquishTransfer(context.Context, uint32, *StagedArtifact, Ready) error
}

// pendingOffer is connection-scoped and copy-free. It spends before custody
// confirmation, so a lost ACK cannot be retried into a launch-authorizing ACK.
type pendingOffer struct {
	mu         sync.Mutex
	artifact   *StagedArtifact
	ready      Ready
	connection uint64
	generation uint32
	host       uint64
	spent      bool
}

func newPendingOffer(a *StagedArtifact, connection uint64, generation uint32, clock PipeV2Clock, host uint64) (*pendingOffer, error) {
	if a == nil || connection == 0 || generation == 0 || clock == nil {
		return nil, failure(StageVerifyArtifact, CodeInvalidInput, nil)
	}
	r := a.Handoff()
	if !r.Valid() {
		return nil, failure(StageVerifyArtifact, CodeInvalidInput, nil)
	}
	// Convert the coordinator's earliest signed expiry to a monotonic deadline
	// exactly once, using one adjacent trusted UTC + monotonic sample, and
	// retain the original host deadline so later callbacks cannot re-anchor
	// validity beyond it.
	utc, mono, _, err := clock.Sample()
	if err != nil || host <= mono {
		return nil, failure(StageVerifyArtifact, CodeMetadataInvalid, err)
	}
	bound, err := bindPipeV2Expiry(time.UnixMilli(int64(r.SignedExpiryUnixMS)), utc, mono, host)
	if err != nil {
		return nil, err
	}
	r.SignedExpiryUnixMS = bound.SignedExpiryUnixMS
	r.MonotonicDeadlineMS = bound.MonotonicDeadlineMS
	r.PublicationAnchorMS = bound.PublicationAnchorMS
	r.ValidFor = min(r.ValidFor, bound.ValidFor)
	if r.ValidFor < time.Millisecond || max(mono, clock.Tick()) >= offerCutoff(r, host) {
		return nil, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	return &pendingOffer{artifact: a, ready: r, connection: connection, generation: generation, host: host}, nil
}

func (o *pendingOffer) offerFrame(seq uint32) (pipeV2Frame, error) {
	p, err := encodePipeV2Ready(o.ready)
	return pipeV2Frame{kind: p2ArtifactReady, seq: seq, generation: o.generation, payload: p}, err
}

func (o *pendingOffer) consume(parent context.Context, connection uint64, generation uint32, nonce []byte, clock PipeV2Clock, custody V2Custody, seq uint32) (pipeV2Frame, time.Time, error) {
	if parent == nil {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeInvalidInput, nil)
	}
	// Spend the nonce and validate the binding atomically before any blocking
	// custody work, so a racing cancellation cannot observe an un-spent offer.
	o.mu.Lock()
	if o.spent || connection != o.connection || generation != o.generation ||
		len(nonce) != 16 || !equalBytes(nonce, o.ready.Nonce[:]) {
		o.mu.Unlock()
		return pipeV2Frame{}, time.Time{}, pipeFault("invalid_consume")
	}
	o.spent = true
	ready := o.ready
	host := o.host
	o.mu.Unlock()

	// Derive the ACK write deadline from a conservative local sample taken at
	// or before the monotonic sample: a later wall-clock read must never extend
	// the cutoff by the sampling delay.
	wallNow := time.Now()
	utc, mono, _, err := clock.Sample()
	if err != nil || utc.IsZero() {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeMetadataInvalid, err)
	}
	cutoff := offerCutoff(ready, host)
	if mono >= cutoff || !utc.Before(time.UnixMilli(int64(ready.SignedExpiryUnixMS))) {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	// The earliest remaining validity bounds custody confirmation, claim
	// revalidation and the READY_CONSUMED write, so none can outlast the signed
	// deadline, the TTL anchor or the host deadline.
	ackDeadline := wallNow.Add(time.Duration(cutoff-mono) * time.Millisecond)
	cctx, cancel := context.WithDeadline(parent, ackDeadline)
	defer cancel()
	if err := cctx.Err(); err != nil {
		return pipeV2Frame{}, time.Time{}, classify(StageVerifyArtifact, err)
	}
	if _, err := o.artifact.Claim(cctx); err != nil {
		return pipeV2Frame{}, time.Time{}, err
	}
	if custody == nil {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeStaging, errors.New("custody confirmation unavailable"))
	}
	var custodyErr error
	if transfer, ok := custody.(V2TransferCustody); ok {
		custodyErr = transfer.ConfirmTransfer(cctx, generation, o.artifact, ready)
	} else {
		custodyErr = custody.Confirm(cctx, o.artifact, ready)
	}
	if custodyErr != nil {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeStaging, custodyErr)
	}
	if err := cctx.Err(); err != nil {
		return pipeV2Frame{}, time.Time{}, classify(StageVerifyArtifact, err)
	}
	if !validOfferAt(ready, clock, host) {
		return pipeV2Frame{}, time.Time{}, failure(StageVerifyArtifact, CodeMetadataExpired, nil)
	}
	return pipeV2Frame{kind: p2ReadyConsumed, seq: seq, generation: o.generation, payload: append([]byte(nil), ready.Nonce[:]...)}, ackDeadline, nil
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	var diff byte
	for i := range a {
		diff |= a[i] ^ b[i]
	}
	return diff == 0
}

// DecodePipeV2ControllerFrame is the fixture decoder; major rejection occurs
// after the header and before any declared payload bytes are consumed.
func DecodePipeV2ControllerFrame(raw []byte) error {
	r := &singleReader{b: raw}
	f, err := readPipeV2Frame(r, true)
	wipe(f.payload)
	if err == nil && r.n != len(raw) {
		return pipeFault("trailing_bytes")
	}
	return err
}

type singleReader struct {
	b []byte
	n int
}

func (r *singleReader) Read(p []byte) (int, error) {
	if r.n == len(r.b) {
		return 0, io.EOF
	}
	n := copy(p, r.b[r.n:])
	r.n += n
	return n, nil
}
