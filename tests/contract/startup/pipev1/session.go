package pipev1

import (
	"bufio"
	"fmt"
	"strconv"
	"strings"
)

type opKind int

const (
	opNone opKind = iota
	opAuth
	opProvision
)

type opStatus int

const (
	opIdle opStatus = iota
	opActive
	opCancelling
	opDone
)

// ControllerSession applies the controller-side receive rules of PIPE_V1.md ("Session rules").
type ControllerSession struct {
	offered    uint8
	offerSent  bool
	negotiated bool
	minor      uint8
	lastSeq    uint32
	gen        uint32
	kind       opKind
	status     opStatus
	channel    uint8
	phase      uint8
	ready      bool
	frames     int
	progStage  uint8
	progDone   uint64
	progTotal  uint64
	terminated bool
}

// Outcome of one received frame.
type Outcome struct {
	Accepted bool
	Dropped  bool
	Err      string
	Type     uint16
	Gen      uint32
}

func (o Outcome) String() string {
	switch {
	case o.Err != "":
		return "error " + o.Err
	case o.Dropped:
		return fmt.Sprintf("drop %s gen=%d", TypeName(o.Type), o.Gen)
	default:
		return fmt.Sprintf("accept %s gen=%d", TypeName(o.Type), o.Gen)
	}
}

func (s *ControllerSession) startGeneration(gen uint32, kind opKind, channel uint8) error {
	if gen <= s.gen {
		return fmt.Errorf("script: generation %d does not increase", gen)
	}
	s.gen, s.kind, s.status, s.channel = gen, kind, opActive, channel
	s.phase, s.ready, s.frames = 0, false, 0
	s.progStage, s.progDone, s.progTotal = 0, 0, 0
	return nil
}

func (s *ControllerSession) terminate(name string, t uint16, gen uint32) Outcome {
	s.terminated = true
	return Outcome{Err: name, Type: t, Gen: gen}
}

// Receive processes the first frame of buf and returns the outcome and bytes consumed.
func (s *ControllerSession) Receive(buf []byte) (Outcome, int) {
	f, n, err := Decode(buf, ProviderToController, false)
	if err != nil {
		name := err.Error()
		if name == "truncated_header" || name == "truncated_payload" {
			name = "truncated"
		}
		return s.terminate(name, 0, 0), len(buf)
	}
	return s.receiveFrame(f), n
}

func (s *ControllerSession) receiveFrame(f *Frame) Outcome {
	if f.Sequence != s.lastSeq+1 {
		return s.terminate("bad_sequence", f.Type, f.Generation)
	}
	s.lastSeq = f.Sequence
	if !s.negotiated {
		if f.Type != TypeHelloAck {
			return s.terminate("handshake_required", f.Type, f.Generation)
		}
		if f.SelectedMinor > s.offered || f.Minor != f.SelectedMinor {
			return s.terminate("unexpected_minor", f.Type, f.Generation)
		}
		s.negotiated, s.minor = true, f.SelectedMinor
		return Outcome{Accepted: true, Type: f.Type, Gen: f.Generation}
	}
	if f.Type == TypeHelloAck {
		return s.terminate("unexpected_type", f.Type, f.Generation)
	}
	if f.Minor != s.minor {
		return s.terminate("unexpected_minor", f.Type, f.Generation)
	}
	if f.Generation > s.gen {
		return s.terminate("bad_generation", f.Type, f.Generation)
	}
	s.frames++
	if s.frames > MaxFramesPerGen {
		return s.terminate("flood", f.Type, f.Generation)
	}
	accept := Outcome{Accepted: true, Type: f.Type, Gen: f.Generation}
	drop := Outcome{Dropped: true, Type: f.Type, Gen: f.Generation}
	if f.Generation < s.gen {
		return drop
	}
	switch s.status {
	case opDone:
		if f.Type == TypeArtifactReady && s.ready {
			return s.terminate("duplicate_ready", f.Type, f.Generation)
		}
		return drop
	case opCancelling:
		if f.Type == TypeCancelled || f.Type == TypeError {
			s.status = opDone
			return accept
		}
		return drop
	}
	switch s.kind {
	case opAuth:
		switch f.Type {
		case TypeEntitlements, TypeError:
			s.status = opDone
			return accept
		default:
			return s.terminate("unexpected_type", f.Type, f.Generation)
		}
	case opProvision:
		switch f.Type {
		case TypeState:
			want := uint8(StateVerifyMetadata)
			if s.phase != 0 {
				want = s.phase + 1
			}
			if f.State != want {
				return s.terminate("invalid_transition", f.Type, f.Generation)
			}
			s.phase = f.State
			s.progStage, s.progDone, s.progTotal = 0, 0, 0
			return accept
		case TypeProgress:
			if f.Stage != s.phase {
				return s.terminate("invalid_progress", f.Type, f.Generation)
			}
			if s.progStage == f.Stage {
				if f.Done < s.progDone || (s.progTotal != 0 && f.Total != s.progTotal) {
					return s.terminate("invalid_progress", f.Type, f.Generation)
				}
			}
			s.progStage, s.progDone, s.progTotal = f.Stage, f.Done, f.Total
			return accept
		case TypeArtifactReady:
			if s.phase != StateVerifyArtifact {
				return s.terminate("invalid_transition", f.Type, f.Generation)
			}
			if f.Channel != s.channel {
				return s.terminate("channel_mismatch", f.Type, f.Generation)
			}
			s.ready, s.status = true, opDone
			return accept
		case TypeError:
			s.status = opDone
			return accept
		default:
			return s.terminate("unexpected_type", f.Type, f.Generation)
		}
	}
	return s.terminate("bad_generation", f.Type, f.Generation)
}

// EOF classifies the end of the stream with remaining unread bytes.
func (s *ControllerSession) EOF(remaining int) string {
	switch {
	case remaining > 0:
		return "truncated"
	case s.status == opActive || s.status == opCancelling:
		return "provider_lost"
	default:
		return "clean"
	}
}

// RunScript executes a controller session scenario (fixtures/pipe-v1/sessions/*.script) against the
// provider byte stream and returns the canonical transcript (the .expect format).
func RunScript(script string, stream []byte) (string, error) {
	var out strings.Builder
	s := &ControllerSession{}
	pos, recvIndex := 0, 0
	sc := bufio.NewScanner(strings.NewReader(script))
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if s.terminated {
			out.WriteString("stop\n")
			return out.String(), nil
		}
		fields := strings.Fields(line)
		arg := func(i int) (uint64, error) {
			if i >= len(fields) {
				return 0, fmt.Errorf("script: %q needs argument %d", line, i)
			}
			return strconv.ParseUint(fields[i], 10, 32)
		}
		switch fields[0] {
		case "offer":
			v, err := arg(1)
			if err != nil {
				return "", err
			}
			s.offered, s.offerSent = uint8(v), true
		case "sign_in":
			v, err := arg(1)
			if err != nil {
				return "", err
			}
			if err := s.startGeneration(uint32(v), opAuth, 0); err != nil {
				return "", err
			}
		case "select":
			v, err := arg(1)
			if err != nil {
				return "", err
			}
			c, err := arg(2)
			if err != nil {
				return "", err
			}
			if err := s.startGeneration(uint32(v), opProvision, uint8(c)); err != nil {
				return "", err
			}
		case "cancel":
			if s.status != opActive {
				return "", fmt.Errorf("script: cancel without an active generation")
			}
			s.status = opCancelling
		case "recv":
			if pos >= len(stream) {
				return "", fmt.Errorf("script: recv past end of stream")
			}
			recvIndex++
			o, n := s.Receive(stream[pos:])
			pos += n
			fmt.Fprintf(&out, "recv %d: %s\n", recvIndex, o)
		case "recv_quiet":
			v, err := arg(1)
			if err != nil {
				return "", err
			}
			accepted, dropped := 0, 0
			failed := false
			for i := 0; i < int(v); i++ {
				if pos >= len(stream) {
					return "", fmt.Errorf("script: recv_quiet past end of stream")
				}
				recvIndex++
				o, n := s.Receive(stream[pos:])
				pos += n
				if o.Err != "" {
					fmt.Fprintf(&out, "recv %d: %s\n", recvIndex, o)
					failed = true
					break
				}
				if o.Dropped {
					dropped++
				} else {
					accepted++
				}
			}
			if !failed {
				fmt.Fprintf(&out, "recv_quiet %d: accepted=%d dropped=%d\n", v, accepted, dropped)
			}
		case "eof":
			fmt.Fprintf(&out, "eof: %s\n", s.EOF(len(stream)-pos))
			pos = len(stream)
		default:
			return "", fmt.Errorf("script: unknown command %q", fields[0])
		}
	}
	if s.terminated && !strings.HasSuffix(out.String(), "stop\n") {
		out.WriteString("stop\n")
	}
	if !s.offerSent {
		return "", fmt.Errorf("script: missing offer")
	}
	if pos != len(stream) {
		return "", fmt.Errorf("script: %d stream bytes not consumed", len(stream)-pos)
	}
	return out.String(), nil
}
