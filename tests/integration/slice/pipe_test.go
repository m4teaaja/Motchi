package slice_test

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"net"
)

// Pipe V2 controller frames, read from contracts/startup/PIPE_V2.md and the
// frozen fixtures/pipe-v2 goldens (never from S08 C++ code).
const (
	pipeMagic      = "MTSP"
	pipeMajor      = 2
	pipeHeader     = 24
	pipeMaxPayload = 96

	fHello        = 0x0001
	fSelect       = 0x0003
	fCancel       = 0x0004
	fOutcome      = 0x0005
	fShutdown     = 0x0006
	fDeviceAuth   = 0x0007
	fConsumeReady = 0x0008

	fHelloAck      = 0x8001
	fState         = 0x8002
	fProgress      = 0x8004
	fError         = 0x8005
	fArtifactReady = 0x8006
	fCancelled     = 0x8007
	fEntitlements  = 0x8008
	fReadyConsumed = 0x8009

	channelStable = 1
	channelBeta   = 2
	channelDev    = 3
)

type pipeFrame struct {
	kind       uint16
	generation uint32
	payload    []byte
}

type pipeController struct {
	conn    net.Conn
	outSeq  uint32
	readSeq uint32
}

func newPipeController(conn net.Conn) *pipeController { return &pipeController{conn: conn} }

func (c *pipeController) write(kind uint16, generation uint32, payload []byte) error {
	if len(payload) > pipeMaxPayload {
		return errors.New("pipe payload too large")
	}
	c.outSeq++
	raw := make([]byte, pipeHeader+len(payload))
	copy(raw, pipeMagic)
	raw[4] = pipeMajor
	binary.LittleEndian.PutUint16(raw[6:8], kind)
	binary.LittleEndian.PutUint32(raw[12:16], c.outSeq)
	binary.LittleEndian.PutUint32(raw[16:20], generation)
	binary.LittleEndian.PutUint32(raw[20:24], uint32(len(payload)))
	copy(raw[24:], payload)
	for len(raw) > 0 {
		n, err := c.conn.Write(raw)
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		raw = raw[n:]
	}
	return nil
}

func (c *pipeController) read() (pipeFrame, error) {
	var h [pipeHeader]byte
	if _, err := io.ReadFull(c.conn, h[:]); err != nil {
		return pipeFrame{}, err
	}
	if string(h[:4]) != pipeMagic {
		return pipeFrame{}, errors.New("bad pipe magic")
	}
	if h[4] != pipeMajor {
		return pipeFrame{}, errors.New("unsupported pipe major")
	}
	kind := binary.LittleEndian.Uint16(h[6:8])
	seq := binary.LittleEndian.Uint32(h[12:16])
	generation := binary.LittleEndian.Uint32(h[16:20])
	n := binary.LittleEndian.Uint32(h[20:24])
	if n > pipeMaxPayload {
		return pipeFrame{}, errors.New("oversize provider payload")
	}
	c.readSeq++
	if seq != c.readSeq {
		return pipeFrame{}, errors.New("provider sequence gap")
	}
	payload := make([]byte, n)
	if _, err := io.ReadFull(c.conn, payload); err != nil {
		// A close after a frame header is a truncated frame, never a clean end
		// of stream, so the cause is deliberately not wrapped.
		return pipeFrame{}, errors.New("truncated provider payload: " + err.Error())
	}
	return pipeFrame{kind: kind, generation: generation, payload: payload}, nil
}

func (c *pipeController) readUntil(kind uint16) (pipeFrame, error) {
	for {
		f, err := c.readMeaningful()
		if err != nil {
			return pipeFrame{}, err
		}
		if f.kind == kind {
			return f, nil
		}
		return pipeFrame{}, errors.New("unexpected provider frame kind=0x" + hex.EncodeToString([]byte{byte(f.kind >> 8), byte(f.kind)}) + " payload=" + hex.EncodeToString(f.payload))
	}
}

// readMeaningful returns the next non-STATE/PROGRESS provider frame, skipping
// the intermediate STATE (4/5/6) and PROGRESS frames that precede an offer.
func (c *pipeController) readMeaningful() (pipeFrame, error) {
	for {
		f, err := c.read()
		if err != nil {
			return pipeFrame{}, err
		}
		if f.kind == fState || f.kind == fProgress {
			continue
		}
		return f, nil
	}
}

func u32le(p []byte) uint32 { return binary.LittleEndian.Uint32(p) }
func u64le(p []byte) uint64 { return binary.LittleEndian.Uint64(p) }
