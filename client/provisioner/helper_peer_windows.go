//go:build windows

package provisioner

import (
	"encoding/binary"
	"errors"
	"io"
	"os"
	"syscall"
)

const (
	helperContextSize = 60
	helperAckSize     = 68
	helperProfileDev  = 1
)

var getTickCount64 = syscall.NewLazyDLL("kernel32.dll").NewProc("GetTickCount64")

type helperContext struct {
	epochStart uint64
	deadline   uint64
	pairID     uint64
	generation uint32
	profile    uint32
	nonce      [16]byte
}

func helperNow() uint64 {
	value, _, _ := getTickCount64.Call()
	return uint64(value)
}

func decodeHelperContext(raw []byte, now uint64) (helperContext, error) {
	var out helperContext
	if len(raw) != helperContextSize || string(raw[:4]) != "MTSC" ||
		binary.LittleEndian.Uint16(raw[4:6]) != 1 || binary.LittleEndian.Uint16(raw[6:8]) != helperContextSize {
		return out, errors.New("invalid helper context")
	}
	out.epochStart = binary.LittleEndian.Uint64(raw[8:16])
	out.deadline = binary.LittleEndian.Uint64(raw[16:24])
	out.pairID = binary.LittleEndian.Uint64(raw[24:32])
	out.generation = binary.LittleEndian.Uint32(raw[32:36])
	out.profile = binary.LittleEndian.Uint32(raw[36:40])
	copy(out.nonce[:], raw[40:56])
	if binary.LittleEndian.Uint32(raw[56:60]) != 0 || out.epochStart == 0 ||
		out.deadline <= out.epochStart || out.deadline-out.epochStart > 120_000 ||
		out.pairID == 0 || out.generation == 0 || out.profile != helperProfileDev ||
		allZero(out.nonce[:]) || now < out.epochStart || now >= out.deadline {
		return helperContext{}, errors.New("invalid helper context")
	}
	return out, nil
}

func encodeHelperAck(c helperContext, pid uint32) []byte {
	raw := make([]byte, helperAckSize)
	copy(raw[:4], "MTHA")
	binary.LittleEndian.PutUint16(raw[4:6], 1)
	binary.LittleEndian.PutUint16(raw[6:8], helperAckSize)
	binary.LittleEndian.PutUint64(raw[8:16], c.epochStart)
	binary.LittleEndian.PutUint64(raw[16:24], c.deadline)
	binary.LittleEndian.PutUint64(raw[24:32], c.pairID)
	binary.LittleEndian.PutUint32(raw[32:36], c.generation)
	binary.LittleEndian.PutUint32(raw[36:40], c.profile)
	copy(raw[40:56], c.nonce[:])
	binary.LittleEndian.PutUint32(raw[56:60], pid)
	return raw
}

// RunStandaloneHelper accepts only the shell's inherited stdin/stdout pair.
// Its first message binds the helper to the shell's shared boot-relative epoch
// and one startup generation. Until an independently enrolled QA/service
// configuration is present, authentication fails closed with a typed status.
func RunStandaloneHelper(in io.Reader, out io.Writer, now func() uint64, pid uint32) error {
	if in == nil || out == nil || now == nil || pid == 0 {
		return errors.New("invalid inherited helper channel")
	}
	_, err := acceptHelperPair(in, out, now, pid)
	if err != nil {
		return err
	}
	first, err := readPipeV2Frame(in, true)
	if err != nil {
		return errors.New("helper handshake failed")
	}
	defer wipe(first.payload)
	if first.kind != p2Hello || first.seq != 1 || first.generation != 0 {
		return pipeFault("handshake_required")
	}
	if err := writeHelperFrame(out, pipeV2Frame{kind: p2HelloAck, seq: 1, payload: make([]byte, 8)}); err != nil {
		return errors.New("helper handshake failed")
	}

	request, err := readPipeV2Frame(in, true)
	if err != nil {
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return nil
		}
		return errors.New("helper request failed")
	}
	defer wipe(request.payload)
	if request.seq != 2 || request.generation != 1 || request.kind != p2DeviceAuth {
		return pipeFault("bad_generation")
	}
	return writeUnavailable(out)
}

func acceptHelperPair(in io.Reader, out io.Writer, now func() uint64, pid uint32) (helperContext, error) {
	var contextBytes [helperContextSize]byte
	if _, err := io.ReadFull(in, contextBytes[:]); err != nil {
		return helperContext{}, errors.New("helper context unavailable")
	}
	c, err := decodeHelperContext(contextBytes[:], now())
	if err != nil {
		return helperContext{}, err
	}
	if err := writeHelperAll(out, encodeHelperAck(c, pid)); err != nil {
		return helperContext{}, errors.New("helper pairing failed")
	}
	return c, nil
}

func writeUnavailable(out io.Writer) error {
	// This local helper build deliberately has no enrolled service configuration.
	// No endpoint, issuer, or CA identity can be supplied by the service itself.
	payload := make([]byte, 24)
	binary.LittleEndian.PutUint16(payload[:2], uint16(CodeUnavailable))
	payload[2] = 1
	payload[3] = 2 // AUTHENTICATING
	if err := writeHelperFrame(out, pipeV2Frame{kind: p2Error, seq: 2, generation: 1, payload: payload}); err != nil {
		return errors.New("helper status write failed")
	}
	return nil
}

func writeHelperAll(out io.Writer, raw []byte) error {
	for len(raw) != 0 {
		written, err := out.Write(raw)
		if err != nil {
			return err
		}
		if written <= 0 || written > len(raw) {
			return io.ErrShortWrite
		}
		raw = raw[written:]
	}
	return nil
}

func writeHelperFrame(out io.Writer, frame pipeV2Frame) error {
	raw, err := encodePipeV2Frame(frame)
	if err != nil {
		return err
	}
	defer wipe(raw)
	return writeHelperAll(out, raw)
}

func runInheritedHelper() error {
	if err := RunStandaloneHelper(os.Stdin, os.Stdout, helperNow, uint32(os.Getpid())); err != nil {
		return err
	}
	return nil
}

// RunStandaloneHelperProcess is the production entry for the fixed inherited
// handles. Callers must not substitute named listeners or argument/env payloads.
func RunStandaloneHelperProcess() error {
	enrollment, err := loadOwnedEnrollment()
	if err != nil {
		return runInheritedHelper()
	}
	if !adoptInheritedProfileLease(os.Stderr.Fd()) {
		return errors.New("supervisor profile lease unavailable")
	}
	return runConfiguredInheritedHelper(enrollment)
}
