package pipev1

import (
	"bytes"
	"encoding/binary"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// The golden corpus lives with the contract. Regenerate bytes only with MOTCHI_UPDATE_GOLDEN=1 and an
// ADR-reviewed contract change; expected transcripts below are hand-written, not derived from the codec.
var corpusDir = filepath.Join("..", "..", "..", "..", "contracts", "startup", "fixtures", "pipe-v1")

type frameVector struct {
	name   string
	dir    Direction
	bytes  func() []byte
	expect string
}

func enc(f Frame) []byte { return Encode(&f) }

func mut(b []byte, fn func([]byte) []byte) []byte { return fn(append([]byte(nil), b...)) }

func put16(b []byte, off int, v uint16) []byte { binary.LittleEndian.PutUint16(b[off:], v); return b }
func put32(b []byte, off int, v uint32) []byte { binary.LittleEndian.PutUint32(b[off:], v); return b }

func seq32(start byte) [32]byte {
	var a [32]byte
	for i := range a {
		a[i] = start + byte(i)
	}
	return a
}

func seq16(start byte) [16]byte {
	var a [16]byte
	for i := range a {
		a[i] = start + byte(i)
	}
	return a
}

var (
	fxHello    = Frame{Type: TypeHello, Sequence: 1}
	fxSignIn   = Frame{Type: TypeSignIn, Sequence: 2, Generation: 1, Username: "qa-user.01", Password: []byte("fixture-password-1")}
	fxSelect   = Frame{Type: TypeSelectBuild, Sequence: 3, Generation: 2, Channel: 2}
	fxHelloAck = Frame{Type: TypeHelloAck, Sequence: 1}
	fxEntAll   = Frame{Type: TypeEntitlements, Sequence: 2, Generation: 1, Channels: []uint8{1, 2, 3}}
	fxState    = Frame{Type: TypeState, Sequence: 4, Generation: 2, State: StateDownload}
	fxProgress = Frame{Type: TypeProgress, Sequence: 5, Generation: 2, Stage: StateDownload, Done: 1048576, Total: 4194304}
	fxError    = Frame{Type: TypeError, Sequence: 6, Generation: 2, Code: 503, Retryable: 1, Stage: StateDownload,
		Correlation: [16]byte{0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}}
	fxReady = Frame{Type: TypeArtifactReady, Sequence: 7, Generation: 2, Profile: 1, Channel: 2, Size: 5242880,
		SHA256: seq32(0x01), Nonce: seq16(0xa0), ValidForMs: 30000}
)

func longUsername() string { return "a" + strings.Repeat("b1.-_", 12) + "xyz" } // 64 bytes

func frameVectors() []frameVector {
	c2p, p2c := ControllerToProvider, ProviderToController
	readyHex := "sha256=0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20 nonce=a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"
	return []frameVector{
		// Valid frames.
		{"valid-hello", c2p, func() []byte { return enc(fxHello) }, "ok HELLO seq=1 gen=0 minor=0 caps=0x00000000"},
		{"valid-hello-future-minor", c2p, func() []byte {
			f := fxHello
			f.Minor, f.Capabilities = 3, 5
			return enc(f)
		}, "ok HELLO seq=1 gen=0 minor=3 caps=0x00000005"},
		{"valid-sign-in", c2p, func() []byte { return enc(fxSignIn) }, "ok SIGN_IN seq=2 gen=1 minor=0 username=qa-user.01 password_len=18"},
		{"valid-sign-in-max", c2p, func() []byte {
			f := fxSignIn
			f.Username, f.Password = longUsername(), bytes.Repeat([]byte("p"), 1024)
			return enc(f)
		}, "ok SIGN_IN seq=2 gen=1 minor=0 username=" + longUsername() + " password_len=1024"},
		{"valid-select-build", c2p, func() []byte { return enc(fxSelect) }, "ok SELECT_BUILD seq=3 gen=2 minor=0 channel=beta"},
		{"valid-cancel", c2p, func() []byte { return enc(Frame{Type: TypeCancel, Sequence: 4, Generation: 2}) }, "ok CANCEL seq=4 gen=2 minor=0"},
		{"valid-launch-outcome", c2p, func() []byte {
			return enc(Frame{Type: TypeLaunchOutcome, Sequence: 5, Generation: 2, Outcome: 1})
		}, "ok LAUNCH_OUTCOME seq=5 gen=2 minor=0 outcome=started"},
		{"valid-shutdown", c2p, func() []byte { return enc(Frame{Type: TypeShutdown, Sequence: 6}) }, "ok SHUTDOWN seq=6 gen=0 minor=0"},
		{"valid-hello-ack", p2c, func() []byte { return enc(fxHelloAck) }, "ok HELLO_ACK seq=1 gen=0 minor=0 selected_minor=0 caps=0x00000000"},
		{"valid-entitlements-all", p2c, func() []byte { return enc(fxEntAll) }, "ok ENTITLEMENTS seq=2 gen=1 minor=0 channels=stable,beta,dev"},
		{"valid-entitlements-none", p2c, func() []byte {
			return enc(Frame{Type: TypeEntitlements, Sequence: 2, Generation: 1})
		}, "ok ENTITLEMENTS seq=2 gen=1 minor=0 channels=none"},
		{"valid-state-download", p2c, func() []byte { return enc(fxState) }, "ok STATE seq=4 gen=2 minor=0 state=Download"},
		{"valid-progress", p2c, func() []byte { return enc(fxProgress) }, "ok PROGRESS seq=5 gen=2 minor=0 stage=Download done=1048576 total=4194304"},
		{"valid-progress-unknown-total", p2c, func() []byte {
			f := fxProgress
			f.Done, f.Total = 10, 0
			return enc(f)
		}, "ok PROGRESS seq=5 gen=2 minor=0 stage=Download done=10 total=0"},
		{"valid-error", p2c, func() []byte { return enc(fxError) },
			"ok ERROR seq=6 gen=2 minor=0 code=network_timeout retryable=1 stage=Download correlation=00112233445566778899aabbccddeeff"},
		{"valid-artifact-ready", p2c, func() []byte { return enc(fxReady) },
			"ok ARTIFACT_READY seq=7 gen=2 minor=0 profile=1 channel=beta size=5242880 " + readyHex + " valid_for_ms=30000"},
		{"valid-cancelled", p2c, func() []byte { return enc(Frame{Type: TypeCancelled, Sequence: 8, Generation: 2}) }, "ok CANCELLED seq=8 gen=2 minor=0"},

		// Header failures, in normative check order.
		{"bad-empty", c2p, func() []byte { return []byte{} }, "error truncated_header"},
		{"bad-short-header", c2p, func() []byte { return enc(fxHello)[:23] }, "error truncated_header"},
		{"bad-magic", c2p, func() []byte { return mut(enc(fxHello), func(b []byte) []byte { b[3] = 'Q'; return b }) }, "error bad_magic"},
		{"bad-major-2", c2p, func() []byte { return mut(enc(fxHello), func(b []byte) []byte { b[4] = 2; return b }) }, "error unsupported_major"},
		{"bad-major-0", p2c, func() []byte { return mut(enc(fxHelloAck), func(b []byte) []byte { b[4] = 0; return b }) }, "error unsupported_major"},
		{"bad-flags", c2p, func() []byte { return mut(enc(fxHello), func(b []byte) []byte { return put16(b, 8, 1) }) }, "error reserved_nonzero"},
		{"bad-header-reserved", p2c, func() []byte { return mut(enc(fxState), func(b []byte) []byte { return put16(b, 10, 0x8000) }) }, "error reserved_nonzero"},
		{"bad-sequence-zero", c2p, func() []byte { return mut(enc(fxSignIn), func(b []byte) []byte { return put32(b, 12, 0) }) }, "error bad_sequence"},
		{"bad-length-over-global", c2p, func() []byte { return mut(enc(fxSignIn), func(b []byte) []byte { return put32(b, 20, MaxPayload+1) }) }, "error payload_too_large"},
		{"bad-length-max-u32", p2c, func() []byte { return mut(enc(fxState), func(b []byte) []byte { return put32(b, 20, 0xFFFFFFFF) }) }, "error payload_too_large"},
		{"bad-unknown-type", c2p, func() []byte { return mut(enc(fxHello), func(b []byte) []byte { return put16(b, 6, 0x0099) }) }, "error unknown_type"},
		{"bad-unknown-type-huge-length", p2c, func() []byte {
			return mut(enc(fxState), func(b []byte) []byte { put16(b, 6, 0x80FF); return put32(b, 20, 1<<20) })
		}, "error payload_too_large"},
		{"bad-wrong-direction", c2p, func() []byte { return enc(fxHelloAck) }, "error wrong_direction"},
		{"bad-wrong-direction-p2c", p2c, func() []byte { return enc(fxSelect) }, "error wrong_direction"},
		{"bad-hello-generation", c2p, func() []byte { return mut(enc(fxHello), func(b []byte) []byte { return put32(b, 16, 1) }) }, "error bad_generation"},
		{"bad-sign-in-generation-zero", c2p, func() []byte { return mut(enc(fxSignIn), func(b []byte) []byte { return put32(b, 16, 0) }) }, "error bad_generation"},
		{"bad-select-over-type-max", c2p, func() []byte { return append(mut(enc(fxSelect), func(b []byte) []byte { return put32(b, 20, 5) }), 0) }, "error payload_too_large"},
		{"bad-select-short", c2p, func() []byte { return mut(enc(fxSelect), func(b []byte) []byte { return put32(b, 20, 3)[:27] }) }, "error bad_length"},
		{"bad-entitlements-over-type-max", p2c, func() []byte {
			return append(mut(enc(fxEntAll), func(b []byte) []byte { return put32(b, 20, 5) }), 0)
		}, "error payload_too_large"},
		{"bad-truncated-payload", c2p, func() []byte { b := enc(fxSignIn); return b[:len(b)-10] }, "error truncated_payload"},
		{"bad-trailing-bytes", c2p, func() []byte { return append(enc(Frame{Type: TypeCancel, Sequence: 4, Generation: 2}), 0) }, "error trailing_bytes"},

		// Payload failures.
		{"bad-sign-in-inner-length", c2p, func() []byte {
			return mut(enc(fxSignIn), func(b []byte) []byte { return put16(b, HeaderSize+1+10, 40) })
		}, "error bad_length"},
		{"bad-sign-in-username-upper", c2p, func() []byte {
			f := fxSignIn
			f.Username = "QA-user"
			return enc(f)
		}, "error invalid_field"},
		{"bad-sign-in-username-leading-dot", c2p, func() []byte {
			f := fxSignIn
			f.Username = ".qa"
			return enc(f)
		}, "error invalid_field"},
		{"bad-sign-in-username-65", c2p, func() []byte {
			f := fxSignIn
			f.Username = longUsername() + "z"
			return enc(f)
		}, "error invalid_field"},
		{"bad-sign-in-password-utf8", c2p, func() []byte {
			f := fxSignIn
			f.Password = []byte{'p', 0xC0, 0xAF}
			return enc(f)
		}, "error invalid_field"},
		{"bad-sign-in-password-empty", c2p, func() []byte {
			f := fxSignIn
			f.Password = nil
			return enc(f)
		}, "error invalid_field"},
		{"bad-select-channel", c2p, func() []byte {
			f := fxSelect
			f.Channel = 4
			return enc(f)
		}, "error invalid_field"},
		{"bad-select-reserved", c2p, func() []byte { return mut(enc(fxSelect), func(b []byte) []byte { b[HeaderSize+2] = 1; return b }) }, "error reserved_nonzero"},
		{"bad-launch-outcome", c2p, func() []byte {
			return enc(Frame{Type: TypeLaunchOutcome, Sequence: 5, Generation: 2, Outcome: 4})
		}, "error invalid_field"},
		{"bad-hello-ack-reserved", p2c, func() []byte { return mut(enc(fxHelloAck), func(b []byte) []byte { b[HeaderSize+1] = 1; return b }) }, "error reserved_nonzero"},
		{"bad-state-controller-owned", p2c, func() []byte {
			f := fxState
			f.State = StateStarting
			return enc(f)
		}, "error invalid_field"},
		{"bad-entitlements-duplicate", p2c, func() []byte {
			f := fxEntAll
			f.Channels = []uint8{1, 1}
			return enc(f)
		}, "error invalid_field"},
		{"bad-entitlements-unordered", p2c, func() []byte {
			f := fxEntAll
			f.Channels = []uint8{3, 1}
			return enc(f)
		}, "error invalid_field"},
		{"bad-entitlements-count", p2c, func() []byte {
			return mut(enc(Frame{Type: TypeEntitlements, Sequence: 2, Generation: 1, Channels: []uint8{1}}), func(b []byte) []byte {
				b[HeaderSize] = 2
				return b
			})
		}, "error bad_length"},
		{"bad-progress-done-over-total", p2c, func() []byte {
			f := fxProgress
			f.Done = f.Total + 1
			return enc(f)
		}, "error invalid_field"},
		{"bad-progress-reserved", p2c, func() []byte { return mut(enc(fxProgress), func(b []byte) []byte { b[HeaderSize+7] = 1; return b }) }, "error reserved_nonzero"},
		{"bad-error-unknown-code", p2c, func() []byte {
			f := fxError
			f.Code = 999
			return enc(f)
		}, "error invalid_field"},
		{"bad-error-retryable-mismatch", p2c, func() []byte {
			f := fxError
			f.Retryable = 0
			return enc(f)
		}, "error invalid_field"},
		{"bad-error-stage", p2c, func() []byte {
			f := fxError
			f.Stage = StateStarting
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-zero-digest", p2c, func() []byte {
			f := fxReady
			f.SHA256 = [32]byte{}
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-zero-nonce", p2c, func() []byte {
			f := fxReady
			f.Nonce = [16]byte{}
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-size-zero", p2c, func() []byte {
			f := fxReady
			f.Size = 0
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-size-over-limit", p2c, func() []byte {
			f := fxReady
			f.Size = MaxArtifactBytes + 1
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-validity", p2c, func() []byte {
			f := fxReady
			f.ValidForMs = MaxHandoffValidMs + 1
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-profile", p2c, func() []byte {
			f := fxReady
			f.Profile = 2
			return enc(f)
		}, "error invalid_field"},
		{"bad-ready-tail-reserved", p2c, func() []byte { return mut(enc(fxReady), func(b []byte) []byte { b[HeaderSize+71] = 1; return b }) }, "error reserved_nonzero"},
	}
}

// --- Session scenarios -----------------------------------------------------------------------------

type sessionVector struct {
	name   string
	script string
	frames func() [][]byte
	expect string
}

// stream numbers provider frames with consecutive sequence values starting at 1.
type stream struct{ seq uint32 }

func (s *stream) f(fr Frame) []byte {
	s.seq++
	fr.Sequence = s.seq
	return Encode(&fr)
}

func ack(s *stream) []byte { return s.f(Frame{Type: TypeHelloAck}) }
func ent(s *stream, gen uint32) []byte {
	return s.f(Frame{Type: TypeEntitlements, Generation: gen, Channels: []uint8{1, 3}})
}
func state(s *stream, gen uint32, st uint8) []byte {
	return s.f(Frame{Type: TypeState, Generation: gen, State: st})
}
func prog(s *stream, gen uint32, stage uint8, done, total uint64) []byte {
	return s.f(Frame{Type: TypeProgress, Generation: gen, Stage: stage, Done: done, Total: total})
}
func ready(s *stream, gen uint32, channel uint8) []byte {
	r := fxReady
	r.Generation, r.Channel = gen, channel
	return s.f(r)
}
func cancelled(s *stream, gen uint32) []byte { return s.f(Frame{Type: TypeCancelled, Generation: gen}) }
func errFrame(s *stream, gen uint32, code uint16, retry, stage uint8) []byte {
	return s.f(Frame{Type: TypeError, Generation: gen, Code: code, Retryable: retry, Stage: stage})
}

func sessionVectors() []sessionVector {
	return []sessionVector{
		{"happy-path", `
offer 0
recv
sign_in 1
recv
select 2 1
recv
recv
recv
recv
recv
recv
eof`, func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ent(s, 1), state(s, 2, 4), state(s, 2, 5), prog(s, 2, 5, 1024, 4096),
				prog(s, 2, 5, 4096, 4096), state(s, 2, 6), ready(s, 2, 1)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept ENTITLEMENTS gen=1
recv 3: accept STATE gen=2
recv 4: accept STATE gen=2
recv 5: accept PROGRESS gen=2
recv 6: accept PROGRESS gen=2
recv 7: accept STATE gen=2
recv 8: accept ARTIFACT_READY gen=2
eof: clean
`},
		{"handshake-required", "offer 0\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ent(s, 1)}
		}, "recv 1: error handshake_required\nstop\n"},
		{"mixed-minor-negotiates-down", "offer 3\nrecv\nsign_in 1\nrecv\neof", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ent(s, 1)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept ENTITLEMENTS gen=1\neof: clean\n"},
		{"minor-mismatch-after-handshake", "offer 0\nrecv\nsign_in 1\nrecv", func() [][]byte {
			s := &stream{}
			a := ack(s)
			e := ent(s, 1)
			e[5] = 1
			return [][]byte{a, e}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error unexpected_minor\nstop\n"},
		{"hello-ack-above-offer", "offer 0\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{s.f(Frame{Type: TypeHelloAck, Minor: 1, SelectedMinor: 1})}
		}, "recv 1: error unexpected_minor\nstop\n"},
		{"unknown-major-mid-stream", "offer 0\nrecv\nsign_in 1\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			a := ack(s)
			e := ent(s, 1)
			e[4] = 2
			return [][]byte{a, e, ent(s, 1)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error unsupported_major\nstop\n"},
		{"sequence-gap", "offer 0\nrecv\nsign_in 1\nrecv", func() [][]byte {
			s := &stream{}
			a := ack(s)
			s.seq++
			return [][]byte{a, ent(s, 1)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error bad_sequence\nstop\n"},
		{"future-generation", "offer 0\nrecv\nsign_in 1\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ent(s, 2)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error bad_generation\nstop\n"},
		{"late-progress-after-cancel-and-retry", `
offer 0
recv
sign_in 1
recv
select 2 1
recv
recv
cancel
recv
recv
select 3 1
recv
recv
recv
recv
eof`, func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ent(s, 1), state(s, 2, 4), state(s, 2, 5), prog(s, 2, 5, 10, 100), cancelled(s, 2),
				prog(s, 2, 5, 20, 100), state(s, 3, 4), errFrame(s, 3, 503, 1, 4), state(s, 3, 5)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept ENTITLEMENTS gen=1
recv 3: accept STATE gen=2
recv 4: accept STATE gen=2
recv 5: drop PROGRESS gen=2
recv 6: accept CANCELLED gen=2
recv 7: drop PROGRESS gen=2
recv 8: accept STATE gen=3
recv 9: accept ERROR gen=3
recv 10: drop STATE gen=3
eof: clean
`},
		{"duplicate-ready", "offer 0\nrecv\nselect 2 1\nrecv\nrecv\nrecv\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 5), state(s, 2, 6), ready(s, 2, 1), ready(s, 2, 1)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept STATE gen=2
recv 3: accept STATE gen=2
recv 4: accept STATE gen=2
recv 5: accept ARTIFACT_READY gen=2
recv 6: error duplicate_ready
stop
`},
		{"ready-after-cancel-is-never-launched", "offer 0\nrecv\nselect 2 1\nrecv\nrecv\nrecv\ncancel\nrecv\nrecv\neof", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 5), state(s, 2, 6), ready(s, 2, 1), cancelled(s, 2)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept STATE gen=2
recv 3: accept STATE gen=2
recv 4: accept STATE gen=2
recv 5: drop ARTIFACT_READY gen=2
recv 6: accept CANCELLED gen=2
eof: clean
`},
		{"ready-before-verify-artifact", "offer 0\nrecv\nselect 2 1\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), ready(s, 2, 1)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\nrecv 3: error invalid_transition\nstop\n"},
		{"state-skips-download", "offer 0\nrecv\nselect 2 1\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 6)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\nrecv 3: error invalid_transition\nstop\n"},
		{"progress-regresses", "offer 0\nrecv\nselect 2 1\nrecv\nrecv\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 5), prog(s, 2, 5, 100, 1000), prog(s, 2, 5, 50, 1000)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept STATE gen=2
recv 3: accept STATE gen=2
recv 4: accept PROGRESS gen=2
recv 5: error invalid_progress
stop
`},
		{"progress-total-changes", "offer 0\nrecv\nselect 2 1\nrecv\nrecv\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 5), prog(s, 2, 5, 100, 1000), prog(s, 2, 5, 200, 2000)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept STATE gen=2
recv 3: accept STATE gen=2
recv 4: accept PROGRESS gen=2
recv 5: error invalid_progress
stop
`},
		{"progress-wrong-stage", "offer 0\nrecv\nselect 2 1\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), prog(s, 2, 5, 1, 2)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\nrecv 3: error invalid_progress\nstop\n"},
		{"ready-channel-mismatch", "offer 0\nrecv\nselect 2 1\nrecv\nrecv\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), state(s, 2, 5), state(s, 2, 6), ready(s, 2, 2)}
		}, `recv 1: accept HELLO_ACK gen=0
recv 2: accept STATE gen=2
recv 3: accept STATE gen=2
recv 4: accept STATE gen=2
recv 5: error channel_mismatch
stop
`},
		{"entitlements-in-provisioning", "offer 0\nrecv\nselect 2 1\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ent(s, 2)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error unexpected_type\nstop\n"},
		{"state-in-authentication", "offer 0\nrecv\nsign_in 1\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 1, 4)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error unexpected_type\nstop\n"},
		{"second-hello-ack", "offer 0\nrecv\nrecv", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), ack(s)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: error unexpected_type\nstop\n"},
		{"flood", "offer 0\nrecv\nselect 2 1\nrecv\nrecv_quiet 1023\nrecv", func() [][]byte {
			s := &stream{}
			out := [][]byte{ack(s), state(s, 2, 4)}
			for i := 0; i < 1024; i++ {
				out = append(out, prog(s, 2, 4, uint64(i), 0))
			}
			return out
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\nrecv_quiet 1023: accepted=1023 dropped=0\nrecv 1026: error flood\nstop\n"},
		{"eof-provider-lost", "offer 0\nrecv\nselect 2 1\nrecv\neof", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\neof: provider_lost\n"},
		{"eof-inside-frame", "offer 0\nrecv\nselect 2 1\nrecv\neof", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), state(s, 2, 4), prog(s, 2, 4, 1, 2)[:10]}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept STATE gen=2\neof: truncated\n"},
		{"auth-failure-then-retry", "offer 0\nrecv\nsign_in 1\nrecv\nsign_in 2\nrecv\nrecv\neof", func() [][]byte {
			s := &stream{}
			return [][]byte{ack(s), errFrame(s, 1, 301, 1, 2), ent(s, 1), ent(s, 2)}
		}, "recv 1: accept HELLO_ACK gen=0\nrecv 2: accept ERROR gen=1\nrecv 3: drop ENTITLEMENTS gen=1\nrecv 4: accept ENTITLEMENTS gen=2\neof: clean\n"},
	}
}

// --- Golden I/O --------------------------------------------------------------------------------------

func updating() bool { return os.Getenv("MOTCHI_UPDATE_GOLDEN") == "1" }

func dirName(d Direction) string {
	if d == ControllerToProvider {
		return "c2p"
	}
	return "p2c"
}

func writeOrCompare(t *testing.T, path string, want []byte) {
	t.Helper()
	if updating() {
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, want, 0o644); err != nil {
			t.Fatal(err)
		}
		return
	}
	got, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("golden %s missing: %v (run with MOTCHI_UPDATE_GOLDEN=1 only for a reviewed contract change)", path, err)
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("golden %s differs from the reference definition", path)
	}
}

func TestFrameCorpus(t *testing.T) {
	var manifest strings.Builder
	manifest.WriteString("# name direction (generated by tests/contract/startup/pipev1; do not edit by hand)\n")
	for _, v := range frameVectors() {
		v := v
		manifest.WriteString(v.name + " " + dirName(v.dir) + "\n")
		t.Run(v.name, func(t *testing.T) {
			raw := v.bytes()
			writeOrCompare(t, filepath.Join(corpusDir, "frames", v.name+".bin"), raw)
			writeOrCompare(t, filepath.Join(corpusDir, "frames", v.name+".expect"), []byte(v.expect+"\n"))
			f, _, err := Decode(raw, v.dir, true)
			if got := RenderResult(f, err); got != v.expect {
				t.Fatalf("decode:\n got  %s\n want %s", got, v.expect)
			}
			if err == nil && !bytes.Equal(Encode(f), raw) {
				t.Fatalf("re-encoding a valid frame changed its bytes")
			}
		})
	}
	writeOrCompare(t, filepath.Join(corpusDir, "frames", "MANIFEST.txt"), []byte(manifest.String()))
}

func TestSessionCorpus(t *testing.T) {
	var manifest strings.Builder
	manifest.WriteString("# controller-side session scenarios (generated by tests/contract/startup/pipev1)\n")
	for _, v := range sessionVectors() {
		v := v
		manifest.WriteString(v.name + "\n")
		t.Run(v.name, func(t *testing.T) {
			raw := bytes.Join(v.frames(), nil)
			script := strings.TrimLeft(v.script, "\n") + "\n"
			writeOrCompare(t, filepath.Join(corpusDir, "sessions", v.name+".script"), []byte(script))
			writeOrCompare(t, filepath.Join(corpusDir, "sessions", v.name+".bin"), raw)
			writeOrCompare(t, filepath.Join(corpusDir, "sessions", v.name+".expect"), []byte(v.expect))
			got, err := RunScript(script, raw)
			if err != nil {
				t.Fatal(err)
			}
			if got != v.expect {
				t.Fatalf("transcript:\n--- got ---\n%s--- want ---\n%s", got, v.expect)
			}
		})
	}
	writeOrCompare(t, filepath.Join(corpusDir, "sessions", "MANIFEST.txt"), []byte(manifest.String()))
}

// Every committed corpus file must be listed in a manifest, so a stray or stale vector cannot linger.
func TestCorpusHasNoUnlistedFiles(t *testing.T) {
	if updating() {
		t.Skip("manifests are being regenerated")
	}
	listed := map[string]bool{"frames/MANIFEST.txt": true, "sessions/MANIFEST.txt": true}
	for _, v := range frameVectors() {
		listed["frames/"+v.name+".bin"], listed["frames/"+v.name+".expect"] = true, true
	}
	for _, v := range sessionVectors() {
		for _, ext := range []string{".script", ".bin", ".expect"} {
			listed["sessions/"+v.name+ext] = true
		}
	}
	for _, sub := range []string{"frames", "sessions"} {
		entries, err := os.ReadDir(filepath.Join(corpusDir, sub))
		if err != nil {
			t.Fatal(err)
		}
		for _, e := range entries {
			if !listed[sub+"/"+e.Name()] {
				t.Errorf("unlisted corpus file %s/%s", sub, e.Name())
			}
		}
	}
}

// Fuzz-style robustness: every truncation and every single-byte corruption of every valid frame must
// decode to a frame or a named error, never panic.
func TestDecodeNeverPanicsOnMutations(t *testing.T) {
	for _, v := range frameVectors() {
		if !strings.HasPrefix(v.name, "valid-") {
			continue
		}
		raw := v.bytes()
		for n := 0; n <= len(raw); n++ {
			_, _, _ = Decode(raw[:n], v.dir, true)
		}
		for i := range raw {
			for _, x := range []byte{0x00, 0x01, 0x7F, 0x80, 0xFF} {
				m := append([]byte(nil), raw...)
				m[i] ^= x
				_, _, _ = Decode(m, v.dir, true)
			}
		}
	}
}
