//go:build windows

package provisioner

import (
	"bytes"
	"encoding/binary"
	"testing"
)

func helperContextFixture() []byte {
	raw := make([]byte, helperContextSize)
	copy(raw[:4], "MTSC")
	binary.LittleEndian.PutUint16(raw[4:6], 1)
	binary.LittleEndian.PutUint16(raw[6:8], helperContextSize)
	binary.LittleEndian.PutUint64(raw[8:16], 100)
	binary.LittleEndian.PutUint64(raw[16:24], 1_000)
	binary.LittleEndian.PutUint64(raw[24:32], 17)
	binary.LittleEndian.PutUint32(raw[32:36], 3)
	binary.LittleEndian.PutUint32(raw[36:40], helperProfileDev)
	copy(raw[40:56], bytes.Repeat([]byte{0x5a}, 16))
	return raw
}

func TestInheritedHelperContextRejectsUnboundAndExpiredPairs(t *testing.T) {
	raw := helperContextFixture()
	if _, err := decodeHelperContext(raw, 100); err != nil {
		t.Fatalf("valid context at epoch start: %v", err)
	}
	if _, err := decodeHelperContext(raw, 1_000); err == nil {
		t.Fatal("accepted context at the exclusive deadline")
	}
	bad := append([]byte(nil), raw...)
	binary.LittleEndian.PutUint64(bad[24:32], 0)
	if _, err := decodeHelperContext(bad, 101); err == nil {
		t.Fatal("accepted zero pair identity")
	}
	bad = append([]byte(nil), raw...)
	bad[56] = 1
	if _, err := decodeHelperContext(bad, 101); err == nil {
		t.Fatal("accepted nonzero reserved field")
	}
}

func TestInheritedHelperPairsThenReturnsTypedUnavailable(t *testing.T) {
	input := bytes.NewBuffer(helperContextFixture())
	for _, frame := range []pipeV2Frame{
		{kind: p2Hello, seq: 1, payload: make([]byte, 4)},
		{kind: p2DeviceAuth, seq: 2, generation: 1, payload: []byte{1, 0, 0, 0}},
	} {
		raw, err := encodePipeV2Frame(frame)
		if err != nil {
			t.Fatal(err)
		}
		input.Write(raw)
	}
	var output bytes.Buffer
	if err := RunStandaloneHelper(input, &output, func() uint64 { return 200 }, 404); err != nil {
		t.Fatalf("helper run failed: %v", err)
	}
	if got := output.Bytes(); len(got) < helperAckSize || string(got[:4]) != "MTHA" ||
		binary.LittleEndian.Uint32(got[56:60]) != 404 {
		t.Fatalf("invalid helper pairing ACK: %x", got[:min(len(got), helperAckSize)])
	}
	reader := bytes.NewReader(output.Bytes()[helperAckSize:])
	ack, err := readPipeV2Frame(reader, false)
	if err != nil || ack.kind != p2HelloAck || ack.seq != 1 || ack.generation != 0 {
		t.Fatalf("HELLO_ACK: frame=%+v err=%v", ack, err)
	}
	status, err := readPipeV2Frame(reader, false)
	if err != nil || status.kind != p2Error || status.seq != 2 || status.generation != 1 ||
		binary.LittleEndian.Uint16(status.payload[:2]) != uint16(CodeUnavailable) || status.payload[2] != 1 || status.payload[3] != 2 {
		t.Fatalf("typed unavailable: frame=%+v err=%v", status, err)
	}
	if reader.Len() != 0 {
		t.Fatalf("unexpected helper output bytes remain: %d", reader.Len())
	}
}
