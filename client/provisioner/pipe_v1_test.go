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

type pipeV1IOProbe struct {
	net.Conn
	reads, writes int
}

func (c *pipeV1IOProbe) Read([]byte) (int, error) {
	c.reads++
	return 0, io.EOF
}

func (c *pipeV1IOProbe) Write([]byte) (int, error) {
	c.writes++
	return 0, io.ErrClosedPipe
}

func TestPipeV1RejectsV2HTTPBeforeReadingPasswordFrame(t *testing.T) {
	for _, tc := range []struct {
		name string
		c    *Coordinator
	}{
		{"transport", &Coordinator{service: &HTTPClient{useV2: true}}},
		{"authenticator", &Coordinator{service: &HTTPClient{}, auth: &HTTPV2Authenticator{}}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			provider, controller := net.Pipe()
			defer provider.Close()
			defer controller.Close()
			probe := &pipeV1IOProbe{Conn: provider}
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			defer cancel()
			err := ServePipeV1Fixture(ctx, probe, tc.c)
			var fault pipeFault
			if !errors.As(err, &fault) || fault != pipeFault("fixture_http_required") {
				t.Errorf("want fixture_http_required, got %v", err)
			}
			if probe.reads != 0 || probe.writes != 0 {
				t.Errorf("rejection touched the stream: %d reads, %d writes", probe.reads, probe.writes)
			}
		})
	}
}
