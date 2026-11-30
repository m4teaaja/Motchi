package provisioner_test

import (
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
)

var golden = filepath.Join("..", "..", "..", "contracts", "startup", "fixtures", "pipe-v1", "frames")

func goldenBytes(t *testing.T, name string) []byte {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(golden, name+".bin"))
	must(t, err)
	return b
}
func TestProviderReadsFrozenControllerCorpus(t *testing.T) {
	data, err := os.ReadFile(filepath.Join(golden, "MANIFEST.txt"))
	must(t, err)
	for _, line := range strings.Split(string(data), "\n") {
		fields := strings.Fields(line)
		if len(fields) != 2 || fields[1] != "c2p" {
			continue
		}
		t.Run(fields[0], func(t *testing.T) {
			raw := goldenBytes(t, fields[0])
			want, err := os.ReadFile(filepath.Join(golden, fields[0]+".expect"))
			must(t, err)
			result := provisioner.DecodePipeV1ControllerFrame(raw)
			expected := strings.Fields(string(want))
			if expected[0] == "ok" {
				must(t, result)
				return
			}
			if result == nil || result.Error() != expected[1] {
				t.Fatalf("got %v, want %s", result, expected[1])
			}
		})
	}
}

type observedFrame struct {
	kind       uint16
	generation uint32
	data       []byte
}

func readProvider(t *testing.T, c net.Conn, seq uint32) observedFrame {
	t.Helper()
	var h [24]byte
	_, err := io.ReadFull(c, h[:])
	must(t, err)
	n := binary.LittleEndian.Uint32(h[20:])
	if n > 72 || string(h[:4]) != "MTSP" || h[4] != 1 || h[5] != 0 || binary.LittleEndian.Uint32(h[12:]) != seq {
		t.Fatal("incorrect provider header")
	}
	data := make([]byte, n)
	_, err = io.ReadFull(c, data)
	must(t, err)
	return observedFrame{binary.LittleEndian.Uint16(h[6:]), binary.LittleEndian.Uint32(h[16:]), data}
}

func sendGolden(t *testing.T, c net.Conn, name string, seq, generation uint32) {
	t.Helper()
	raw := goldenBytes(t, name)
	defer clear(raw)
	binary.LittleEndian.PutUint32(raw[12:16], seq)
	binary.LittleEndian.PutUint32(raw[16:20], generation)
	_, err := c.Write(raw)
	must(t, err)
}

func TestV1UIFixtureSignedReadyAndCancelAcknowledgement(t *testing.T) {
	for _, scenario := range []string{"ready", "cancel", "grant-withdrawn"} {
		t.Run(scenario, func(t *testing.T) {
			ctx := bounded(t)
			f := newReleaseFixture(t, 9)
			trust := shellTrust(t, ctx, f)
			bundle := f.bundle(t, 1, 1, fixtureNow.Add(time.Minute))
			started := make(chan struct{})
			var posts, revokes, gets atomic.Int32
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.Method != http.MethodPost && r.Header.Get("Authorization") != "Bearer "+fixtureToken {
					t.Error("missing fixture authorization")
				}
				responseHeaders(w, "application/json")
				switch r.URL.Path {
				case "/v1/sessions":
					posts.Add(1)
					var credentials struct {
						Username string
						Password string
					}
					err := json.NewDecoder(io.LimitReader(r.Body, 16<<10)).Decode(&credentials)
					if r.Method != http.MethodPost || err != nil || credentials.Username != "qa-user.01" || len(credentials.Password) != 18 {
						t.Error("unexpected frozen fixture sign-in")
					}
					w.WriteHeader(http.StatusCreated)
					_, _ = fmt.Fprintf(w, `{"accessToken":%q,"account":"qa-user.01","entitlements":["stable"],"expiresAt":"2026-11-29T13:00:00Z"}`, fixtureToken)
				case "/v1/me":
					_, _ = io.WriteString(w, `{"account":"qa-user.01","entitlements":["stable"],"expiresAt":"2026-11-29T13:00:00Z"}`)
				case "/v1/releases/metadata/timestamp.json":
					_, _ = w.Write(bundle.Timestamp)
				case "/v1/releases/metadata/1.snapshot.json":
					_, _ = w.Write(bundle.Snapshot)
				case "/v1/releases/metadata/1.targets.json":
					_, _ = w.Write(bundle.Targets)
				case "/v1/releases/metadata/1.stable.json":
					_, _ = w.Write(bundle.Channel)
				case "/v1/releases/targets/" + target:
					gets.Add(1)
					close(started)
					if scenario == "cancel" {
						select {
						case <-ctx.Done():
						case <-r.Context().Done():
						}
						return
					}
					if scenario == "grant-withdrawn" {
						w.WriteHeader(http.StatusForbidden)
						_, _ = fmt.Fprintf(w, `{"error":"forbidden","requestId":%q}`, requestID)
						return
					}
					responseHeaders(w, "application/octet-stream")
					w.Header().Set("Content-Length", fmt.Sprint(len(payload)))
					_, _ = w.Write(payload)
				case "/v1/sessions/current":
					if r.Method != http.MethodDelete {
						t.Error("session cleanup used wrong method")
					}
					revokes.Add(1)
					w.WriteHeader(http.StatusNoContent)
				default:
					t.Error("unexpected service path")
					w.WriteHeader(http.StatusNotFound)
				}
			}))
			defer s.Close()
			httpClient := tlsClient(t, s, true)
			c, err := provisioner.New(httpClient, nil, trust)
			must(t, err)
			shell, helper := net.Pipe()
			defer shell.Close()
			deadline, _ := ctx.Deadline()
			must(t, shell.SetDeadline(deadline))
			provider := make(chan error, 1)
			go func() { provider <- provisioner.ServePipeV1Fixture(ctx, helper, c) }()
			sendGolden(t, shell, "valid-hello-future-minor", 1, 0)
			e := readProvider(t, shell, 1)
			if e.kind != 0x8001 || e.generation != 0 || len(e.data) != 8 || e.data[0] != 0 {
				t.Fatal("bad negotiation")
			}
			sendGolden(t, shell, "valid-sign-in", 2, 1)
			e = readProvider(t, shell, 2)
			if e.kind != 0x8003 || e.generation != 1 || string(e.data) != "\x01\x01" {
				t.Fatalf("unexpected entitlements: type %x", e.kind)
			}
			selectFrame := goldenBytes(t, "valid-select-build")
			binary.LittleEndian.PutUint32(selectFrame[12:16], 3)
			binary.LittleEndian.PutUint32(selectFrame[16:20], 2)
			selectFrame[24] = 1
			_, err = shell.Write(selectFrame)
			must(t, err)
			for i, stage := range []byte{4, 5} {
				e = readProvider(t, shell, uint32(3+i))
				if e.kind != 0x8002 || e.generation != 2 || e.data[0] != stage {
					t.Fatal("bad provisioning stage")
				}
			}
			receive(t, ctx, started)
			switch scenario {
			case "cancel":
				sendGolden(t, shell, "valid-cancel", 4, 2)
				e = readProvider(t, shell, 5)
				if e.kind != 0x8007 || e.generation != 2 || len(e.data) != 0 {
					t.Fatalf("unexpected cancel completion = %x", e.kind)
				}
				emptyStage(t, trust.StagingRoot)
				sendGolden(t, shell, "valid-shutdown", 5, 0)
			case "grant-withdrawn":
				e = readProvider(t, shell, 5)
				if e.kind != 0x8005 || e.generation != 2 || len(e.data) != 24 ||
					binary.LittleEndian.Uint16(e.data) != uint16(provisioner.CodeNotEntitled) || e.data[3] != 5 {
					t.Fatal("grant withdrawal did not produce a typed download error")
				}
				emptyStage(t, trust.StagingRoot)
				sendGolden(t, shell, "valid-shutdown", 4, 0)
			case "ready":
				e = readProvider(t, shell, 5)
				if e.kind != 0x8004 || e.data[0] != 5 || binary.LittleEndian.Uint64(e.data[8:]) != uint64(len(payload)) {
					t.Fatal("bad download progress")
				}
				e = readProvider(t, shell, 6)
				if e.kind != 0x8002 || e.data[0] != 6 {
					t.Fatal("bad artifact stage")
				}
				e = readProvider(t, shell, 7)
				if e.kind != 0x8006 || e.generation != 2 || len(e.data) != 72 || binary.LittleEndian.Uint32(e.data[64:68]) != 60_000 {
					t.Fatal("invalid signed Ready frame")
				}
				outcome := goldenBytes(t, "valid-launch-outcome")
				binary.LittleEndian.PutUint32(outcome[12:16], 4)
				binary.LittleEndian.PutUint32(outcome[16:20], 2)
				outcome[24] = 3
				_, err = shell.Write(outcome)
				must(t, err)
				sendGolden(t, shell, "valid-shutdown", 5, 0)
			}
			must(t, receive(t, ctx, provider))
			emptyStage(t, trust.StagingRoot)
			if posts.Load() != 1 || gets.Load() != 1 || revokes.Load() != 1 {
				t.Fatal("unexpected login, transfer or revocation counts")
			}
		})
	}
}

func TestMalformedLivePipeStopsBeforeAuthentication(t *testing.T) {
	ctx := bounded(t)
	var requests atomic.Int32
	s := httptest.NewTLSServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) { requests.Add(1) }))
	defer s.Close()
	httpClient := tlsClient(t, s, true)
	c, err := provisioner.NewFixture(httpClient, nil, fakeVerifier{}, fixtureHost, t.TempDir(), func() time.Time { return fixtureNow })
	must(t, err)
	shell, helper := net.Pipe()
	defer shell.Close()
	deadline, _ := ctx.Deadline()
	must(t, shell.SetDeadline(deadline))
	result := make(chan error, 1)
	go func() { result <- provisioner.ServePipeV1Fixture(ctx, helper, c) }()
	// Oversized length with no payload. The provider must terminate from the header alone.
	raw := goldenBytes(t, "bad-length-over-global")
	_, err = shell.Write(raw[:24])
	must(t, err)
	if err := receive(t, ctx, result); err == nil || err.Error() != "payload_too_large" {
		t.Fatalf("result = %v", err)
	}
	if requests.Load() != 0 {
		t.Fatal("malformed frame reached network")
	}
}
