// Package pipev1 is the test-only Go reference codec for the Motchi startup pipe binding V1
// (contracts/startup/PIPE_V1.md). It exists to pin the golden corpus from Go; the provider (S06) and the
// controller (S08) own their production codecs and must reproduce the same corpus. Never imported by a
// shipping package (enforced by build/ci/foundation).
package pipev1

import (
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"strings"
	"unicode/utf8"
)

// Header and bounds (mirrors include/motchi/startup_pipe_v1.h; cross-checked by tests).
const (
	Major             = 1
	Minor             = 0
	HeaderSize        = 24
	MaxPayload        = 1091
	MaxFrame          = HeaderSize + MaxPayload
	MaxFramesPerGen   = 1024
	MaxQueuedFrames   = 16
	MaxUsernameBytes  = 64
	MaxPasswordBytes  = 1024
	MaxArtifactBytes  = 134217728
	MaxHandoffValidMs = 60000
	ProfileStandalone = 1
)

// Frame types.
const (
	TypeHello         uint16 = 0x0001
	TypeSignIn        uint16 = 0x0002
	TypeSelectBuild   uint16 = 0x0003
	TypeCancel        uint16 = 0x0004
	TypeLaunchOutcome uint16 = 0x0005
	TypeShutdown      uint16 = 0x0006
	TypeHelloAck      uint16 = 0x8001
	TypeState         uint16 = 0x8002
	TypeEntitlements  uint16 = 0x8003
	TypeProgress      uint16 = 0x8004
	TypeError         uint16 = 0x8005
	TypeArtifactReady uint16 = 0x8006
	TypeCancelled     uint16 = 0x8007
)

// Direction of a frame.
type Direction int

const (
	ControllerToProvider Direction = iota // c2p
	ProviderToController                  // p2c
)

// Startup states (contracts/startup/startup-v1.json).
const (
	StateSignedOut      = 1
	StateAuthenticating = 2
	StateSelectBuild    = 3
	StateVerifyMetadata = 4
	StateDownload       = 5
	StateVerifyArtifact = 6
	StateStarting       = 7
	StateReady          = 8
	StateCancelling     = 9
	StateFailed         = 10
)

var stateNames = map[uint8]string{
	1: "SignedOut", 2: "Authenticating", 3: "SelectBuild", 4: "VerifyMetadata", 5: "Download",
	6: "VerifyArtifact", 7: "Starting", 8: "Ready", 9: "Cancelling", 10: "Failed",
}

var channelNames = map[uint8]string{1: "stable", 2: "beta", 3: "dev"}

var outcomeNames = map[uint8]string{1: "started", 2: "failed", 3: "abandoned"}

// ErrorInfo is one row of the typed error table.
type ErrorInfo struct {
	Name      string
	Retryable bool
}

// Errors is the startup error table (contracts/startup/startup-v1.json).
var Errors = map[uint16]ErrorInfo{
	101: {"protocol_violation", false}, 102: {"version_unsupported", false},
	201: {"invalid_input", false},
	301: {"authentication_failed", true}, 302: {"session_expired", true},
	401: {"not_entitled", false}, 402: {"entitlement_withdrawn", false},
	501: {"network_unreachable", true}, 502: {"tls_identity", false}, 503: {"network_timeout", true},
	504: {"redirect_refused", false}, 505: {"response_too_large", false}, 506: {"truncated_response", true},
	601: {"rate_limited", true}, 602: {"service_unavailable", true}, 603: {"unexpected_status", false},
	701: {"metadata_invalid", false}, 702: {"metadata_expired", false}, 703: {"rollback_detected", false},
	704: {"no_compatible_target", false},
	801: {"artifact_size_mismatch", true}, 802: {"artifact_digest_mismatch", true}, 803: {"staging_failed", true},
	901: {"cancelled", true}, 902: {"already_running", false}, 903: {"start_failed", true},
	904:  {"readiness_timeout", true},
	1001: {"internal", false},
}

type typeInfo struct {
	name     string
	dir      Direction
	min, max uint32
	genZero  bool // generation must be 0 (else >= 1)
}

var types = map[uint16]typeInfo{
	TypeHello:         {"HELLO", ControllerToProvider, 4, 4, true},
	TypeSignIn:        {"SIGN_IN", ControllerToProvider, 5, 1091, false},
	TypeSelectBuild:   {"SELECT_BUILD", ControllerToProvider, 4, 4, false},
	TypeCancel:        {"CANCEL", ControllerToProvider, 0, 0, false},
	TypeLaunchOutcome: {"LAUNCH_OUTCOME", ControllerToProvider, 4, 4, false},
	TypeShutdown:      {"SHUTDOWN", ControllerToProvider, 0, 0, true},
	TypeHelloAck:      {"HELLO_ACK", ProviderToController, 8, 8, true},
	TypeState:         {"STATE", ProviderToController, 4, 4, false},
	TypeEntitlements:  {"ENTITLEMENTS", ProviderToController, 1, 4, false},
	TypeProgress:      {"PROGRESS", ProviderToController, 24, 24, false},
	TypeError:         {"ERROR", ProviderToController, 24, 24, false},
	TypeArtifactReady: {"ARTIFACT_READY", ProviderToController, 72, 72, false},
	TypeCancelled:     {"CANCELLED", ProviderToController, 0, 0, false},
}

// Frame is a decoded frame. Only the fields of its type are meaningful.
type Frame struct {
	Type       uint16
	Minor      uint8
	Sequence   uint32
	Generation uint32

	Capabilities  uint32 // HELLO, HELLO_ACK
	SelectedMinor uint8  // HELLO_ACK
	Username      string // SIGN_IN
	Password      []byte // SIGN_IN
	Channel       uint8  // SELECT_BUILD, ARTIFACT_READY
	Outcome       uint8  // LAUNCH_OUTCOME
	State         uint8  // STATE
	Channels      []uint8
	Stage         uint8 // PROGRESS, ERROR
	Done, Total   uint64
	Code          uint16
	Retryable     uint8
	Correlation   [16]byte
	Profile       uint32
	Size          uint64
	SHA256        [32]byte
	Nonce         [16]byte
	ValidForMs    uint32
}

// DecodeError carries the stable name of a validation failure.
type DecodeError struct{ Name string }

func (e *DecodeError) Error() string { return e.Name }

func fail(name string) error { return &DecodeError{name} }

// TypeName returns the canonical name of a frame type, or "" if unknown.
func TypeName(t uint16) string { return types[t].name }

func validUsername(b []byte) bool {
	if len(b) < 1 || len(b) > MaxUsernameBytes {
		return false
	}
	for i, c := range b {
		lower := c >= 'a' && c <= 'z'
		digit := c >= '0' && c <= '9'
		if i == 0 {
			if !lower && !digit {
				return false
			}
			continue
		}
		if !lower && !digit && c != '.' && c != '_' && c != '-' {
			return false
		}
	}
	return true
}

func allZero(b []byte) bool {
	for _, c := range b {
		if c != 0 {
			return false
		}
	}
	return true
}

// Decode validates and decodes the first frame of buf, expecting direction dir. If single is true the
// buffer must contain exactly one frame. It returns the frame and the number of bytes consumed.
func Decode(buf []byte, dir Direction, single bool) (*Frame, int, error) {
	if len(buf) < HeaderSize {
		return nil, 0, fail("truncated_header")
	}
	if buf[0] != 0x4D || buf[1] != 0x54 || buf[2] != 0x53 || buf[3] != 0x50 {
		return nil, 0, fail("bad_magic")
	}
	if buf[4] != Major {
		return nil, 0, fail("unsupported_major")
	}
	le := binary.LittleEndian
	f := &Frame{Minor: buf[5], Type: le.Uint16(buf[6:]), Sequence: le.Uint32(buf[12:]), Generation: le.Uint32(buf[16:])}
	if le.Uint16(buf[8:]) != 0 || le.Uint16(buf[10:]) != 0 {
		return nil, 0, fail("reserved_nonzero")
	}
	if f.Sequence == 0 {
		return nil, 0, fail("bad_sequence")
	}
	n := le.Uint32(buf[20:])
	if n > MaxPayload {
		return nil, 0, fail("payload_too_large")
	}
	ti, ok := types[f.Type]
	if !ok {
		return nil, 0, fail("unknown_type")
	}
	if ti.dir != dir {
		return nil, 0, fail("wrong_direction")
	}
	if ti.genZero != (f.Generation == 0) {
		return nil, 0, fail("bad_generation")
	}
	if n > ti.max {
		return nil, 0, fail("payload_too_large")
	}
	if n < ti.min || (ti.min == ti.max && n != ti.min) {
		return nil, 0, fail("bad_length")
	}
	total := HeaderSize + int(n)
	if len(buf) < total {
		return nil, 0, fail("truncated_payload")
	}
	if single && len(buf) != total {
		return nil, 0, fail("trailing_bytes")
	}
	if err := decodePayload(f, buf[HeaderSize:total]); err != nil {
		return nil, 0, err
	}
	return f, total, nil
}

func decodePayload(f *Frame, p []byte) error {
	le := binary.LittleEndian
	switch f.Type {
	case TypeHello:
		f.Capabilities = le.Uint32(p)
	case TypeSignIn:
		ulen := int(p[0])
		if 1+ulen+2 > len(p) {
			return fail("bad_length")
		}
		user := p[1 : 1+ulen]
		plen := int(le.Uint16(p[1+ulen:]))
		if 3+ulen+plen != len(p) {
			return fail("bad_length")
		}
		pw := p[3+ulen:]
		if !validUsername(user) || plen < 1 || plen > MaxPasswordBytes || !utf8.Valid(pw) || strings.ContainsRune(string(pw), 0) {
			return fail("invalid_field")
		}
		f.Username = string(user)
		f.Password = append([]byte(nil), pw...)
	case TypeSelectBuild:
		if !allZero(p[1:4]) {
			return fail("reserved_nonzero")
		}
		if p[0] < 1 || p[0] > 3 {
			return fail("invalid_field")
		}
		f.Channel = p[0]
	case TypeLaunchOutcome:
		if !allZero(p[1:4]) {
			return fail("reserved_nonzero")
		}
		if p[0] < 1 || p[0] > 3 {
			return fail("invalid_field")
		}
		f.Outcome = p[0]
	case TypeHelloAck:
		if !allZero(p[1:4]) {
			return fail("reserved_nonzero")
		}
		f.SelectedMinor = p[0]
		f.Capabilities = le.Uint32(p[4:])
	case TypeState:
		if !allZero(p[1:4]) {
			return fail("reserved_nonzero")
		}
		if p[0] < StateVerifyMetadata || p[0] > StateVerifyArtifact {
			return fail("invalid_field")
		}
		f.State = p[0]
	case TypeEntitlements:
		count := int(p[0])
		if count > 3 {
			return fail("invalid_field")
		}
		if len(p) != 1+count {
			return fail("bad_length")
		}
		prev := uint8(0)
		for _, c := range p[1:] {
			if c < 1 || c > 3 || c <= prev {
				return fail("invalid_field")
			}
			prev = c
		}
		f.Channels = append([]uint8{}, p[1:]...)
	case TypeProgress:
		if !allZero(p[1:8]) {
			return fail("reserved_nonzero")
		}
		f.Stage, f.Done, f.Total = p[0], le.Uint64(p[8:]), le.Uint64(p[16:])
		if f.Stage < StateVerifyMetadata || f.Stage > StateVerifyArtifact || (f.Total != 0 && f.Done > f.Total) {
			return fail("invalid_field")
		}
	case TypeError:
		if !allZero(p[4:8]) {
			return fail("reserved_nonzero")
		}
		f.Code, f.Retryable, f.Stage = le.Uint16(p), p[2], p[3]
		copy(f.Correlation[:], p[8:24])
		info, known := Errors[f.Code]
		stageOK := f.Stage == StateAuthenticating || (f.Stage >= StateVerifyMetadata && f.Stage <= StateVerifyArtifact) || f.Stage == StateCancelling
		if !known || f.Retryable > 1 || (f.Retryable == 1) != info.Retryable || !stageOK {
			return fail("invalid_field")
		}
	case TypeArtifactReady:
		if !allZero(p[5:8]) || !allZero(p[68:72]) {
			return fail("reserved_nonzero")
		}
		f.Profile, f.Channel, f.Size = le.Uint32(p), p[4], le.Uint64(p[8:])
		copy(f.SHA256[:], p[16:48])
		copy(f.Nonce[:], p[48:64])
		f.ValidForMs = le.Uint32(p[64:])
		if f.Profile != ProfileStandalone || f.Channel < 1 || f.Channel > 3 || f.Size < 1 || f.Size > MaxArtifactBytes ||
			allZero(f.SHA256[:]) || allZero(f.Nonce[:]) || f.ValidForMs < 1 || f.ValidForMs > MaxHandoffValidMs {
			return fail("invalid_field")
		}
	case TypeCancel, TypeShutdown, TypeCancelled:
	}
	return nil
}

// Encode produces the canonical bytes of f. It does not validate; tests decode what they encode.
func Encode(f *Frame) []byte {
	le := binary.LittleEndian
	var p []byte
	switch f.Type {
	case TypeHello:
		p = le.AppendUint32(nil, f.Capabilities)
	case TypeSignIn:
		p = append(p, byte(len(f.Username)))
		p = append(p, f.Username...)
		p = le.AppendUint16(p, uint16(len(f.Password)))
		p = append(p, f.Password...)
	case TypeSelectBuild:
		p = []byte{f.Channel, 0, 0, 0}
	case TypeLaunchOutcome:
		p = []byte{f.Outcome, 0, 0, 0}
	case TypeHelloAck:
		p = le.AppendUint32([]byte{f.SelectedMinor, 0, 0, 0}, f.Capabilities)
	case TypeState:
		p = []byte{f.State, 0, 0, 0}
	case TypeEntitlements:
		p = append([]byte{byte(len(f.Channels))}, f.Channels...)
	case TypeProgress:
		p = append([]byte{f.Stage}, make([]byte, 7)...)
		p = le.AppendUint64(p, f.Done)
		p = le.AppendUint64(p, f.Total)
	case TypeError:
		p = le.AppendUint16(nil, f.Code)
		p = append(p, f.Retryable, f.Stage, 0, 0, 0, 0)
		p = append(p, f.Correlation[:]...)
	case TypeArtifactReady:
		p = le.AppendUint32(nil, f.Profile)
		p = append(p, f.Channel, 0, 0, 0)
		p = le.AppendUint64(p, f.Size)
		p = append(p, f.SHA256[:]...)
		p = append(p, f.Nonce[:]...)
		p = le.AppendUint32(p, f.ValidForMs)
		p = append(p, 0, 0, 0, 0)
	}
	h := []byte{0x4D, 0x54, 0x53, 0x50, Major, f.Minor}
	h = le.AppendUint16(h, f.Type)
	h = le.AppendUint16(h, 0)
	h = le.AppendUint16(h, 0)
	h = le.AppendUint32(h, f.Sequence)
	h = le.AppendUint32(h, f.Generation)
	h = le.AppendUint32(h, uint32(len(p)))
	return append(h, p...)
}

func names(m map[uint8]string, v uint8) string {
	if s, ok := m[v]; ok {
		return s
	}
	return fmt.Sprintf("unknown(%d)", v)
}

// Render returns the canonical one-line text of a decoded frame (the .expect format).
func Render(f *Frame) string {
	var b strings.Builder
	fmt.Fprintf(&b, "ok %s seq=%d gen=%d minor=%d", TypeName(f.Type), f.Sequence, f.Generation, f.Minor)
	switch f.Type {
	case TypeHello:
		fmt.Fprintf(&b, " caps=0x%08x", f.Capabilities)
	case TypeSignIn:
		fmt.Fprintf(&b, " username=%s password_len=%d", f.Username, len(f.Password))
	case TypeSelectBuild:
		fmt.Fprintf(&b, " channel=%s", names(channelNames, f.Channel))
	case TypeLaunchOutcome:
		fmt.Fprintf(&b, " outcome=%s", names(outcomeNames, f.Outcome))
	case TypeHelloAck:
		fmt.Fprintf(&b, " selected_minor=%d caps=0x%08x", f.SelectedMinor, f.Capabilities)
	case TypeState:
		fmt.Fprintf(&b, " state=%s", names(stateNames, f.State))
	case TypeEntitlements:
		list := make([]string, 0, len(f.Channels))
		for _, c := range f.Channels {
			list = append(list, names(channelNames, c))
		}
		if len(list) == 0 {
			list = append(list, "none")
		}
		fmt.Fprintf(&b, " channels=%s", strings.Join(list, ","))
	case TypeProgress:
		fmt.Fprintf(&b, " stage=%s done=%d total=%d", names(stateNames, f.Stage), f.Done, f.Total)
	case TypeError:
		fmt.Fprintf(&b, " code=%s retryable=%d stage=%s correlation=%s", Errors[f.Code].Name, f.Retryable,
			names(stateNames, f.Stage), hex.EncodeToString(f.Correlation[:]))
	case TypeArtifactReady:
		fmt.Fprintf(&b, " profile=%d channel=%s size=%d sha256=%s nonce=%s valid_for_ms=%d", f.Profile,
			names(channelNames, f.Channel), f.Size, hex.EncodeToString(f.SHA256[:]), hex.EncodeToString(f.Nonce[:]), f.ValidForMs)
	}
	return b.String()
}

// RenderResult renders a decode outcome: the frame line or "error <name>".
func RenderResult(f *Frame, err error) string {
	if err != nil {
		return "error " + err.Error()
	}
	return Render(f)
}
