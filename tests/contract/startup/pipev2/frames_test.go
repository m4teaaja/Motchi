// Package pipev2 contains test-only references for both ends of the V2 binding.
package pipev2

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"io"
	"math"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var root = filepath.Join("..", "..", "..", "..", "contracts", "startup")
var le = binary.LittleEndian

type frameType struct {
	ID              uint16
	Name, Direction string
	Min, Max        int
	Control         bool
}

type layout struct {
	Major, Minor, HeaderBytes, MaxPayloadBytes, MaxFrameBytes int
	MaxFramesPerGeneration, MaxQueuedFrames                   int
	Magic                                                     string
	Offsets, OfferOffsets, Outcomes                           map[string]int
	Types                                                     []frameType
}

type startup struct {
	Version string
	States  []struct {
		ID    int
		Name  string
		Async bool
	}
	Channels []struct {
		ID   int
		Name string
	}
	Errors []struct {
		Code      uint16
		Name      string
		Retryable bool
	}
	Events                                              []struct{ Name string }
	Transitions                                         []struct{ From, Event, To string }
	Limits, AuthRequestModes, AuthResultModes, Profiles map[string]int
}

func load(t *testing.T, path string, dest any) {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(root, path))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := strictjson.Parse(raw, 1<<20, 32); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(raw, dest); err != nil {
		t.Fatal(err)
	}
}

func hexBytes(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil || hex.EncodeToString(b) != s {
		t.Fatalf("noncanonical fixture hex: %q", s)
	}
	return b
}

func decode(r io.Reader, direction string, types map[uint16]frameType, codes map[uint16]byte) (uint16, uint32, uint32, []byte, string) {
	var h [24]byte
	bad := func(s string) (uint16, uint32, uint32, []byte, string) { return 0, 0, 0, nil, s }
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return bad("truncated_header")
	}
	if string(h[:4]) != "MTSP" {
		return bad("bad_magic")
	}
	if h[4] != 2 {
		return bad("unsupported_major")
	}
	if h[5] != 0 {
		return bad("unexpected_minor")
	}
	if !zero(h[8:12]) {
		return bad("reserved_nonzero")
	}
	seq, gen, size := le.Uint32(h[12:]), le.Uint32(h[16:]), le.Uint32(h[20:])
	if seq == 0 {
		return bad("bad_sequence")
	}
	if size > 96 {
		return bad("payload_too_large")
	}
	id := le.Uint16(h[6:])
	kind, ok := types[id]
	if !ok {
		return bad("unknown_type")
	}
	if kind.Direction != direction {
		return bad("wrong_direction")
	}
	if kind.Control != (gen == 0) {
		return bad("bad_generation")
	}
	if size > uint32(kind.Max) {
		return bad("payload_too_large")
	}
	if size < uint32(kind.Min) {
		return bad("bad_length")
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(r, payload); err != nil {
		return bad("truncated_payload")
	}
	if v, ok := r.(*bytes.Reader); ok && v.Len() != 0 {
		return bad("trailing_bytes")
	}
	if fault := validate(id, payload, codes); fault != "" {
		return bad(fault)
	}
	return id, seq, gen, payload, ""
}

func zero(b []byte) bool  { return bytes.Count(b, []byte{0}) == len(b) }
func channel(b byte) bool { return b >= 1 && b <= 3 }

func validate(id uint16, p []byte, codes map[uint16]byte) string {
	var reserved []byte
	ok := true
	switch id {
	case 1, 0x8001:
		reserved = p
	case 3, 5, 0x8002:
		reserved = p[1:]
		ok = channel(p[0])
		if id == 0x8002 {
			ok = p[0] >= 4 && p[0] <= 6
		}
	case 7:
		reserved = p[2:]
		ok = (p[0] == 1 && p[1] <= 1) || (p[0] == 2 && p[1] == 0)
	case 8, 0x8009:
		ok = !zero(p)
	case 0x8004:
		reserved = p[1:8]
		done, total := le.Uint64(p[8:]), le.Uint64(p[16:])
		ok = p[0] >= 4 && p[0] <= 6 && (total == 0 || done <= total)
	case 0x8005:
		reserved = p[4:8]
		retry, known := codes[le.Uint16(p)]
		ok = known && p[2] == retry && strings.ContainsRune("\x02\x04\x05\x06\x09\x0b\x0c", rune(p[3]))
	case 0x8006:
		reserved = append(append([]byte{}, p[5:8]...), p[68:72]...)
		size, ttl, utc := le.Uint64(p[8:]), uint64(le.Uint32(p[64:])), le.Uint64(p[72:])
		expiry, published := le.Uint64(p[80:]), le.Uint64(p[88:])
		ok = le.Uint32(p) == 1 && channel(p[4]) && size >= 1 && size <= 134217728 &&
			!zero(p[16:48]) && !zero(p[48:64]) && ttl >= 1 && ttl <= 60000 &&
			utc >= 1 && utc <= 253402300799999 && expiry > published && math.MaxUint64-published >= ttl
	case 0x8008:
		if int(p[1])+2 != len(p) {
			return "bad_length"
		}
		ok = p[0] == 1 || p[0] == 2
		var prev byte
		for _, c := range p[2:] {
			ok = ok && channel(c) && c > prev
			prev = c
		}
	}
	if !zero(reserved) {
		return "reserved_nonzero"
	}
	if !ok {
		return "invalid_field"
	}
	return ""
}

type fixture struct {
	Name, Direction, Payload, Wire, Error string
	Type                                  uint16
	Sequence, Generation                  uint32
}

func encode(f fixture, p []byte) []byte {
	var out bytes.Buffer
	out.WriteString("MTSP\x02\x00")
	out.Write(le.AppendUint16(nil, f.Type))
	out.Write(make([]byte, 4))
	for _, value := range []uint32{f.Sequence, f.Generation, uint32(len(p))} {
		out.Write(le.AppendUint32(nil, value))
	}
	out.Write(p)
	return out.Bytes()
}

type headerOnly struct {
	reader *bytes.Reader
	read   int
}

func (r *headerOnly) Read(p []byte) (int, error) {
	r.read += len(p)
	if r.read > 24 {
		panic("attempted mixed-major payload read")
	}
	return r.reader.Read(p)
}

func TestV2PeerGoldens(t *testing.T) {
	var l layout
	var s startup
	var fixtures []fixture
	load(t, "pipe-v2.json", &l)
	load(t, "startup-v2.json", &s)
	load(t, "fixtures/pipe-v2/frames.json", &fixtures)
	types, codes := map[uint16]frameType{}, map[uint16]byte{}
	for _, ft := range l.Types {
		types[ft.ID] = ft
	}
	for _, e := range s.Errors {
		codes[e.Code] = 0
		if e.Retryable {
			codes[e.Code] = 1
		}
	}
	for _, f := range fixtures {
		peer := "provider"
		if f.Direction == "P" {
			peer = "consumer"
		}
		t.Run(peer+"/"+f.Name, func(t *testing.T) {
			wire, payload := hexBytes(t, f.Wire), hexBytes(t, f.Payload)
			var source io.Reader = bytes.NewReader(wire)
			if f.Error == "unsupported_major" {
				source = &headerOnly{reader: bytes.NewReader(wire)}
			}
			id, seq, gen, p, err := decode(source, f.Direction, types, codes)
			if err != f.Error {
				t.Fatalf("got %q, want %q", err, f.Error)
			}
			if err != "" {
				return
			}
			if id != f.Type || seq != f.Sequence || gen != f.Generation || !bytes.Equal(p, payload) {
				t.Fatal("decoded frame differs from golden")
			}
			if got := encode(f, payload); !bytes.Equal(got, wire) {
				t.Fatalf("encoded %x, want %x", got, wire)
			}
		})
	}
}

var define = regexp.MustCompile("(?m)^#define (MOTCHI_[A-Z0-9_]+) (0x[0-9a-f]+|[0-9]+)\\r?$")

func checkHeader(t *testing.T, name, prefix string, want map[string]int) {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(root, "include", "motchi", name))
	if err != nil {
		t.Fatal(err)
	}
	got := map[string]int{}
	for _, m := range define.FindAllStringSubmatch(string(raw), -1) {
		v, err := strconv.ParseInt(m[2], 0, 32)
		if err != nil {
			t.Fatal(err)
		}
		got[strings.TrimPrefix(m[1], prefix)] = int(v)
	}
	for key, v := range want {
		if n, ok := got[key]; !ok || n != v {
			t.Errorf("%s %s = %d, want %d", name, key, n, v)
		}
		delete(got, key)
	}
	if len(got) > 0 {
		t.Errorf("unverified defines: %v", got)
	}
}

func TestV2BindingsAndStateTable(t *testing.T) {
	var l layout
	var s startup
	load(t, "pipe-v2.json", &l)
	load(t, "startup-v2.json", &s)
	if l.Major != 2 || l.Minor != 0 || l.Magic != "MTSP" || l.HeaderBytes != 24 || l.MaxPayloadBytes != 96 ||
		l.MaxFrameBytes != 120 || l.MaxFramesPerGeneration != 1024 || l.MaxQueuedFrames != 16 || len(l.Types) != 15 || s.Version != "2.0" {
		t.Fatalf("unexpected V2 identity or bounds")
	}
	dp := map[string]int{"MAJOR": 2, "MINOR": 0, "HEADER_SIZE": 24, "MAX_PAYLOAD": 96, "MAX_FRAME": 120, "MAX_FRAMES_PER_GENERATION": 1024, "MAX_QUEUED_FRAMES": 16}
	for p, m := range map[string]map[string]int{"OFFSET_": l.Offsets, "OFFER_OFFSET_": l.OfferOffsets, "OUTCOME_": l.Outcomes} {
		for k, v := range m {
			dp[p+k] = v
		}
	}
	for _, ft := range l.Types {
		dp[ft.Name] = int(ft.ID)
		k := "PAYLOAD_" + ft.Name
		if ft.Min == ft.Max {
			dp[k] = ft.Min
		} else {
			dp[k+"_MIN"], dp[k+"_MAX"] = ft.Min, ft.Max
		}
	}
	checkHeader(t, "startup_pipe_v2.h", "MOTCHI_SP_V2_", dp)
	ds := map[string]int{"SHA256_BYTES": 32, "NONCE_BYTES": 16, "CORRELATION_ID_BYTES": 16, "PROFILE_STANDALONE_DEV": s.Profiles["standalone_dev"]}
	states, events := map[string]bool{}, map[string]bool{}
	camel := regexp.MustCompile("([a-z])([A-Z])")
	for _, st := range s.States {
		states[st.Name] = st.Async
		ds["STATE_"+strings.ToUpper(camel.ReplaceAllString(st.Name, "${1}_${2}"))] = st.ID
	}
	for _, e := range s.Events {
		events[e.Name] = true
	}
	for _, e := range s.Errors {
		ds["ERR_"+strings.ToUpper(e.Name)] = int(e.Code)
	}
	for _, c := range s.Channels {
		ds["CHANNEL_"+strings.ToUpper(c.Name)] = c.ID
	}
	for p, m := range map[string]map[string]int{"": s.Limits, "REQUEST_": s.AuthRequestModes, "RESULT_": s.AuthResultModes} {
		for k, v := range m {
			ds[p+strings.ToUpper(k)] = v
		}
	}
	checkHeader(t, "startup_v2.h", "MOTCHI_STARTUP_V2_", ds)
	edges := map[string]string{}
	for _, edge := range s.Transitions {
		_, from := states[edge.From]
		_, to := states[edge.To]
		key := edge.From + "/" + edge.Event
		if !from || !to || !events[edge.Event] || edge.From == "Ready" || edges[key] != "" {
			t.Errorf("invalid edge %+v", edge)
		}
		edges[key] = edge.To
	}
	for state, async := range states {
		if async && (edges[state+"/failure"] != "Failed" || state != "Cancelling" && edges[state+"/cancel"] != "Cancelling") {
			t.Errorf("unbounded %s", state)
		}
	}
	for key, want := range map[string]string{"VerifyArtifact/offer_pending": "OfferPending", "OfferPending/consume_ready": "ConsumePending",
		"ConsumePending/ready_consumed": "Starting", "Starting/runtime_ready": "Ready", "Cancelling/cancel_complete": "Failed", "Failed/retry": "Authenticating"} {
		if edges[key] != want {
			t.Errorf("%s: got %q, want %q", key, edges[key], want)
		}
	}
}
