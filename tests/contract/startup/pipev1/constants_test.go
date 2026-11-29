package pipev1

import (
	"bufio"
	"encoding/json"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

var contractDir = filepath.Join("..", "..", "..", "..", "contracts", "startup")

var defineRE = regexp.MustCompile(`^#define\s+(MOTCHI_[A-Z0-9_]+)\s+(0x[0-9A-Fa-f]+|[0-9]+)\b`)

func readDefines(t *testing.T, name string) map[string]uint64 {
	t.Helper()
	f, err := os.Open(filepath.Join(contractDir, "include", "motchi", name))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	out := map[string]uint64{}
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		m := defineRE.FindStringSubmatch(strings.TrimSpace(sc.Text()))
		if m == nil {
			continue
		}
		v, err := strconv.ParseUint(m[2], 0, 64)
		if err != nil {
			t.Fatalf("%s: %v", m[1], err)
		}
		if _, dup := out[m[1]]; dup {
			t.Fatalf("duplicate define %s", m[1])
		}
		out[m[1]] = v
	}
	return out
}

func TestPipeHeaderMatchesReference(t *testing.T) {
	d := readDefines(t, "startup_pipe_v1.h")
	want := map[string]uint64{
		"MOTCHI_SP_MAJOR": Major, "MOTCHI_SP_MINOR": Minor, "MOTCHI_SP_HEADER_SIZE": HeaderSize,
		"MOTCHI_SP_MAX_PAYLOAD": MaxPayload, "MOTCHI_SP_MAX_FRAME": MaxFrame,
		"MOTCHI_SP_MAX_FRAMES_PER_GENERATION": MaxFramesPerGen, "MOTCHI_SP_MAX_QUEUED_FRAMES": MaxQueuedFrames,
		"MOTCHI_SP_MAGIC_0": 0x4D, "MOTCHI_SP_MAGIC_1": 0x54, "MOTCHI_SP_MAGIC_2": 0x53, "MOTCHI_SP_MAGIC_3": 0x50,
		"MOTCHI_SP_OFFSET_MAGIC": 0, "MOTCHI_SP_OFFSET_MAJOR": 4, "MOTCHI_SP_OFFSET_MINOR": 5, "MOTCHI_SP_OFFSET_TYPE": 6,
		"MOTCHI_SP_OFFSET_FLAGS": 8, "MOTCHI_SP_OFFSET_RESERVED": 10, "MOTCHI_SP_OFFSET_SEQUENCE": 12,
		"MOTCHI_SP_OFFSET_GENERATION": 16, "MOTCHI_SP_OFFSET_PAYLOAD_LENGTH": 20,
		"MOTCHI_SP_OUTCOME_STARTED": 1, "MOTCHI_SP_OUTCOME_FAILED": 2, "MOTCHI_SP_OUTCOME_ABANDONED": 3,
	}
	for code, ti := range types {
		want["MOTCHI_SP_"+ti.name] = uint64(code)
		if ti.min == ti.max {
			want["MOTCHI_SP_PAYLOAD_"+ti.name] = uint64(ti.min)
		} else {
			want["MOTCHI_SP_PAYLOAD_"+ti.name+"_MIN"] = uint64(ti.min)
			want["MOTCHI_SP_PAYLOAD_"+ti.name+"_MAX"] = uint64(ti.max)
		}
		if ti.max > MaxPayload {
			t.Errorf("%s maximum %d exceeds the global maximum", ti.name, ti.max)
		}
	}
	for k, v := range want {
		got, ok := d[k]
		if !ok {
			t.Errorf("header lacks %s", k)
		} else if got != v {
			t.Errorf("%s = %d in header, %d in reference", k, got, v)
		}
	}
	for k := range d {
		if _, ok := want[k]; !ok {
			t.Errorf("header defines %s, which the reference does not check", k)
		}
	}
}

type startupJSON struct {
	Contract string `json:"contract"`
	Version  string `json:"version"`
	States   []struct {
		ID    int    `json:"id"`
		Name  string `json:"name"`
		Owner string `json:"owner"`
		Async bool   `json:"async"`
	} `json:"states"`
	Events []struct {
		Name          string `json:"name"`
		Source        string `json:"source"`
		NewGeneration bool   `json:"new_generation"`
	} `json:"events"`
	Transitions []struct {
		From  string `json:"from"`
		Event string `json:"event"`
		To    string `json:"to"`
		Guard string `json:"guard"`
	} `json:"transitions"`
	Channels []struct {
		ID   int    `json:"id"`
		Name string `json:"name"`
	} `json:"channels"`
	Errors []struct {
		Code      int    `json:"code"`
		Name      string `json:"name"`
		Retryable bool   `json:"retryable"`
	} `json:"errors"`
	Limits map[string]int `json:"limits"`
}

func loadStartupJSON(t *testing.T) startupJSON {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(contractDir, "startup-v1.json"))
	if err != nil {
		t.Fatal(err)
	}
	dec := json.NewDecoder(strings.NewReader(string(raw)))
	dec.DisallowUnknownFields()
	var s startupJSON
	if err := dec.Decode(&s); err != nil {
		t.Fatal(err)
	}
	return s
}

func screaming(name string) string {
	var b strings.Builder
	for i, r := range name {
		if r >= 'A' && r <= 'Z' && i > 0 {
			b.WriteByte('_')
		}
		b.WriteRune(r)
	}
	return strings.ToUpper(b.String())
}

func TestStartupHeaderJSONAndReferenceAgree(t *testing.T) {
	s := loadStartupJSON(t)
	d := readDefines(t, "startup_v1.h")
	if s.Contract != "motchi-startup" || s.Version != "1.0" {
		t.Fatalf("unexpected contract identity %s %s", s.Contract, s.Version)
	}
	checked := map[string]bool{}
	expect := func(name string, v uint64) {
		checked[name] = true
		got, ok := d[name]
		if !ok || got != v {
			t.Errorf("startup_v1.h %s = %d (present %v), want %d", name, got, ok, v)
		}
	}
	for _, st := range s.States {
		expect("MOTCHI_STARTUP_STATE_"+screaming(st.Name), uint64(st.ID))
		if stateNames[uint8(st.ID)] != st.Name {
			t.Errorf("reference state %d is %q, JSON %q", st.ID, stateNames[uint8(st.ID)], st.Name)
		}
	}
	for _, c := range s.Channels {
		expect("MOTCHI_STARTUP_CHANNEL_"+strings.ToUpper(c.Name), uint64(c.ID))
		if channelNames[uint8(c.ID)] != c.Name {
			t.Errorf("reference channel %d mismatch", c.ID)
		}
	}
	if len(s.Errors) != len(Errors) {
		t.Errorf("JSON has %d errors, reference %d", len(s.Errors), len(Errors))
	}
	for _, e := range s.Errors {
		expect("MOTCHI_STARTUP_ERR_"+strings.ToUpper(e.Name), uint64(e.Code))
		ref, ok := Errors[uint16(e.Code)]
		if !ok || ref.Name != e.Name || ref.Retryable != e.Retryable {
			t.Errorf("error %d: JSON %+v, reference %+v", e.Code, e, ref)
		}
		if e.Code/100 < 1 || e.Code/100 > 10 {
			t.Errorf("error %d has no category", e.Code)
		}
	}
	limits := map[string]string{
		"username_bytes": "MOTCHI_STARTUP_MAX_USERNAME_BYTES", "password_bytes": "MOTCHI_STARTUP_MAX_PASSWORD_BYTES",
		"channels": "MOTCHI_STARTUP_MAX_CHANNELS", "artifact_bytes": "MOTCHI_STARTUP_MAX_ARTIFACT_BYTES",
		"handoff_validity_ms": "MOTCHI_STARTUP_MAX_HANDOFF_VALIDITY_MS",
	}
	for k, def := range limits {
		v, ok := s.Limits[k]
		if !ok {
			t.Errorf("JSON lacks limit %s", k)
		}
		expect(def, uint64(v))
	}
	expect("MOTCHI_STARTUP_CORRELATION_ID_BYTES", 16)
	expect("MOTCHI_STARTUP_SHA256_BYTES", 32)
	expect("MOTCHI_STARTUP_NONCE_BYTES", 16)
	expect("MOTCHI_STARTUP_PROFILE_STANDALONE_DEV", ProfileStandalone)
	for k := range d {
		if !checked[k] {
			t.Errorf("startup_v1.h defines %s, which no check covers", k)
		}
	}
}

// The state machine is closed and every asynchronous state can be cancelled and can fail.
func TestStateMachineIsComplete(t *testing.T) {
	s := loadStartupJSON(t)
	states := map[string]bool{}
	async := map[string]bool{}
	for _, st := range s.States {
		states[st.Name] = true
		async[st.Name] = st.Async
	}
	events := map[string]bool{}
	for _, e := range s.Events {
		events[e.Name] = true
	}
	edges := map[string]map[string]int{}
	for _, tr := range s.Transitions {
		if !states[tr.From] || !states[tr.To] || !events[tr.Event] {
			t.Errorf("transition %+v names an unknown state or event", tr)
		}
		if edges[tr.From] == nil {
			edges[tr.From] = map[string]int{}
		}
		edges[tr.From][tr.Event]++
		if edges[tr.From][tr.Event] > 1 && tr.Guard == "" {
			t.Errorf("ambiguous unguarded transition %s --%s-->", tr.From, tr.Event)
		}
	}
	for name, a := range async {
		if !a {
			continue
		}
		if name != "Cancelling" && edges[name]["cancel"] == 0 {
			t.Errorf("async state %s has no cancel edge", name)
		}
		if edges[name]["failure"] == 0 {
			t.Errorf("async state %s has no failure exit", name)
		}
	}
	if len(edges["Ready"]) != 0 {
		t.Errorf("Ready must be terminal for the startup flow")
	}
	// Reachability from SignedOut.
	reach := map[string]bool{"SignedOut": true}
	for changed := true; changed; {
		changed = false
		for _, tr := range s.Transitions {
			if reach[tr.From] && !reach[tr.To] {
				reach[tr.To], changed = true, true
			}
		}
	}
	for name := range states {
		if !reach[name] {
			t.Errorf("state %s is unreachable", name)
		}
	}
}
