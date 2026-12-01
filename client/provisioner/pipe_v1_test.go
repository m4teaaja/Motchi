package provisioner

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"testing"
	"time"
)

func TestPipeErrorFrameRedactsInternalCause(t *testing.T) {
	provider, controller := net.Pipe()
	defer provider.Close()
	defer controller.Close()
	if err := controller.SetReadDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	const sentinel = "private fixture credential"
	done := make(chan error, 1)
	go func() {
		w := pipeWriter{conn: provider}
		done <- w.fail(17, failure(StageAuthenticate, CodeAuthentication, errors.New(sentinel)))
	}()
	var frame [48]byte
	if _, err := io.ReadFull(controller, frame[:]); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	raw := frame[:]
	if bytes.Contains(raw, []byte(sentinel)) || binary.LittleEndian.Uint16(raw[6:8]) != pError ||
		binary.LittleEndian.Uint32(raw[16:20]) != 17 || binary.LittleEndian.Uint32(raw[20:24]) != 24 ||
		binary.LittleEndian.Uint16(raw[24:26]) != uint16(CodeAuthentication) || raw[26] != 1 || raw[27] != 2 ||
		!bytes.Equal(raw[28:], make([]byte, 20)) {
		t.Fatal("error frame must carry only the frozen typed fields")
	}
}

func TestPipeV1RejectsV2HTTPBeforeReadingPasswordFrame(t *testing.T) {
	provider, controller := net.Pipe()
	defer provider.Close()
	defer controller.Close()
	c := &Coordinator{service: &HTTPClient{useV2: true}}
	err := ServePipeV1Fixture(context.Background(), provider, c)
	if err == nil {
		t.Fatal("V1 fixture accepted a V2-configured transport")
	}
	if err := controller.SetReadDeadline(time.Now().Add(25 * time.Millisecond)); err != nil {
		t.Fatal(err)
	}
	var b [1]byte
	if _, err := controller.Read(b[:]); err == nil {
		t.Fatal("rejected V1 fixture consumed or responded on the stream")
	}
}
