package slice_test

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/binary"
	"errors"
	"io"
	"math/big"
	"net"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strconv"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
)

// Composed fault matrix (INT-02, standalone slice). Every case runs the real S07
// service over loopback TLS, the real S06 coordinator and the Pipe V2 binding.
//
// Expected code, retryable flag and stage are derived from the documented
// mapping, not from observed output:
//   - contracts/startup/STARTUP_V1.md:62-74 (code, name and retryable table)
//   - contracts/startup/PIPE_V2.md:19 (ERROR = u16 code, u8 retryable, u8 stage)
//   - client/provisioner/provisioner.go:35-40 (stage numbers)
//   - client/provisioner/provisioner.go:94-103 (retryable per code)
//   - client/provisioner/provisioner.go:989-1001 (classify keeps code, sets stage)
//   - client/provisioner/provisioner.go:540-560 (download, size and digest checks)
//   - client/provisioner/http.go:139, 159-161, 173-181 (request timeout, TLS, ctx)
//   - client/provisioner/http_v1.go:266-291 (target GET checks, truncation)
//   - client/provisioner/http_v1.go:351-353 (exact Content-Type media check)
//   - client/provisioner/release.go:205-220 (TUF failures, default metadata_invalid)
//
// Existing coverage (before this file): slice_test.go covers the allowed startup,
// the zero-grant denial (401 at stage 4), mid-download cancellation with one staged
// byte, and a second fresh download. No other test injects the faults below.
//
// Replacement writers act only on an otherwise valid 200 target response: the
// signed octet-stream Content-Type and the signed Content-Length. A case is
// "fired" only when its replacement actually changes that response.
const (
	faultTargetPrefix = "/v1/releases/targets/"
	faultTimestampURL = "/v1/releases/metadata/timestamp.json"
	faultReadTimeout  = 10 * time.Second
)

var errFaultStalled = errors.New("fault fixture: stalled target write")

type faultExpect struct {
	code      uint16
	retryable bool
	stage     byte
}

type faultOutcome struct {
	offered   bool
	consumed  bool
	code      uint16
	retryable byte
	stage     byte
	custody   int
}

// faultEvidence is written by handler wrappers and read by the case checks.
type faultEvidence struct {
	applied atomic.Bool  // a replacement actually changed a valid target response
	reached atomic.Int64 // requests that reached the real service handler
}

type faultCase struct {
	name        string
	expect      faultExpect
	withBrowser bool
	wrapped     bool // a replacement must fire, or the case proves nothing
	setup       func(t *testing.T, ev *faultEvidence) *harness
	verify      func(t *testing.T, h *harness, ev *faultEvidence) // extra evidence and controls
}

// TestSliceFaultMatrix runs each fault against a fresh composed harness.
func TestSliceFaultMatrix(t *testing.T) {
	cases := []faultCase{
		{
			// Content-Length is the signed size; the body stops at half and the
			// connection is aborted, as the service does for its own short stream.
			name:        "truncated_target_body",
			expect:      faultExpect{code: 506, retryable: true, stage: 5},
			withBrowser: true,
			wrapped:     true,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				return newHarness(t, targetFault(func(w http.ResponseWriter, _ *http.Request) http.ResponseWriter {
					return &truncatingWriter{targetGate: targetGate{ResponseWriter: w}, limit: int64(len(slicePayload) / 2), applied: &ev.applied}
				}))
			},
		},
		{
			// One byte flipped at offset 0; length is unchanged, so only the digest differs.
			name:        "corrupted_target_byte_same_length",
			expect:      faultExpect{code: 802, retryable: true, stage: 6},
			withBrowser: true,
			wrapped:     true,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				return newHarness(t, targetFault(func(w http.ResponseWriter, _ *http.Request) http.ResponseWriter {
					return &flipWriter{targetGate: targetGate{ResponseWriter: w}, at: 0, applied: &ev.applied}
				}))
			},
		},
		{
			// A signed timestamp field changes; the signature no longer verifies.
			name:        "corrupted_metadata_byte",
			expect:      faultExpect{code: 701, retryable: false, stage: 4},
			withBrowser: true,
			wrapped:     true,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				return newHarness(t, timestampFault(&ev.applied))
			},
		},
		{
			// Headers and one byte arrive, then the body stalls until the helper's
			// request timeout (5s) cancels the request.
			name:        "stalled_target_download_timeout",
			expect:      faultExpect{code: 503, retryable: true, stage: 5},
			withBrowser: true,
			wrapped:     true,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				h := newHarness(t, targetFault(func(w http.ResponseWriter, r *http.Request) http.ResponseWriter {
					return &stallWriter{targetGate: targetGate{ResponseWriter: w}, ctx: r.Context(), applied: &ev.applied}
				}))
				h.helper = h.newFaultHelper(h.caPool, 5*time.Second, h.fixture.root, h.fixture.rootID, h.store)
				return h
			},
		},
		{
			name:        "unexpected_content_type_on_target",
			expect:      faultExpect{code: 101, retryable: false, stage: 5},
			withBrowser: true,
			wrapped:     true,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				return newHarness(t, targetFault(func(w http.ResponseWriter, _ *http.Request) http.ResponseWriter {
					return &mediaTypeWriter{targetGate: targetGate{ResponseWriter: w}, value: "text/plain; charset=utf-8", applied: &ev.applied}
				}))
			},
		},
		{
			// The helper trusts an unrelated CA. The TLS identity failure must stop
			// every helper request before the service handler; a control with the
			// correct CA then completes the same startup.
			name:        "helper_trusts_different_tls_ca",
			expect:      faultExpect{code: 502, retryable: false, stage: 2},
			withBrowser: false,
			setup: func(t *testing.T, ev *faultEvidence) *harness {
				h := newHarness(t, countRequests(ev))
				h.helper = h.newFaultHelper(unrelatedCAPool(t), 0, h.fixture.root, h.fixture.rootID, h.store)
				return h
			},
			verify: func(t *testing.T, h *harness, ev *faultEvidence) {
				if n := ev.reached.Load(); n != 0 {
					t.Fatalf("%d request(s) reached the service handler; a TLS identity failure must stop before it", n)
				}
				h.helper = h.newFaultHelper(h.caPool, 0, h.fixture.root, h.fixture.rootID, h.store)
				ctl := runFaultPipe(t, h, true, true)
				if !ctl.offered || !ctl.consumed || ctl.custody != 1 {
					t.Fatalf("control with the correct CA: offered=%t consumed=%t custody=%d, want a full startup",
						ctl.offered, ctl.consumed, ctl.custody)
				}
			},
		},
		{
			// The helper is enrolled with another TUF root. Metadata must be fetched
			// and rejected, with no target request; a control with the correct root
			// and a fresh enrolled store then completes the same startup.
			name:        "helper_enrolled_with_different_tuf_root",
			expect:      faultExpect{code: 701, retryable: false, stage: 4},
			withBrowser: true,
			setup: func(t *testing.T, _ *faultEvidence) *harness {
				h := newHarness(t)
				other := newSignedFixture(t, slicePayload)
				h.helper = h.newFaultHelper(h.caPool, 0, other.root, other.rootID, h.enrolledStore("trust-other", other.rootID))
				return h
			},
			verify: func(t *testing.T, h *harness, _ *faultEvidence) {
				targets, metadata := h.countRoutes()
				if metadata == 0 || targets != 0 {
					t.Fatalf("metadata requests=%d target requests=%d; want metadata fetched and no target requested", metadata, targets)
				}
				h.helper = h.newFaultHelper(h.caPool, 0, h.fixture.root, h.fixture.rootID, h.enrolledStore("trust-control", h.fixture.rootID))
				ctl := runFaultPipe(t, h, true, true)
				if !ctl.offered || !ctl.consumed || ctl.custody != 1 {
					t.Fatalf("control with the correct root: offered=%t consumed=%t custody=%d, want a full startup",
						ctl.offered, ctl.consumed, ctl.custody)
				}
			},
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			ev := &faultEvidence{}
			h := tc.setup(t, ev)
			got := runFaultPipe(t, h, tc.withBrowser, false)
			if tc.wrapped && !ev.applied.Load() {
				t.Fatal("injected fault never fired on a valid 200 target response; this case proves nothing")
			}
			if tc.verify != nil {
				tc.verify(t, h, ev)
			}
			assertFault(t, got, tc.expect)
		})
	}
}

// runFaultPipe drives one Pipe V2 startup. With consume=false it stops at the first
// ERROR (fault runs). With consume=true it confirms an offer and expects the full
// handoff (control runs).
func runFaultPipe(t *testing.T, h *harness, withBrowser, consume bool) faultOutcome {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	helper := h.helper
	serverConn, clientConn := net.Pipe()
	defer clientConn.Close()
	pipeErr := make(chan error, 1)
	go func() {
		pipeErr <- provisioner.ServePipeV2Fixture(ctx, serverConn, helper.coordinator, helper.authFunc, helper.pipeClock, helper.custody, fakeReadiness{})
	}()
	pc := newPipeController(clientConn)
	_ = clientConn.SetDeadline(time.Now().Add(40 * time.Second))
	if err := pc.write(fHello, 0, []byte{0, 0, 0, 0}); err != nil {
		t.Fatalf("hello: %v", err)
	}
	if ack, err := pc.read(); err != nil || ack.kind != fHelloAck {
		t.Fatalf("hello ack kind=%x err=%v", ack.kind, err)
	}
	if err := pc.write(fDeviceAuth, 1, []byte{1, 0, 0, 0}); err != nil {
		t.Fatalf("device auth: %v", err)
	}
	if withBrowser {
		h.runBrowserLeg()
		if _, err := pc.readUntil(fEntitlements); err != nil {
			t.Fatalf("entitlements: %v", err)
		}
		if err := pc.write(fSelect, 2, []byte{3, 0, 0, 0}); err != nil {
			t.Fatalf("select: %v", err)
		}
	}
	offer, errFrame, err := readOffer(pc)
	if err != nil {
		t.Fatalf("provider frame: %v", err)
	}
	var out faultOutcome
	switch {
	case offer.kind == fArtifactReady:
		out.offered = true
		if !consume {
			// A fault run must end in ERROR; assertFault reports the offer.
			return out
		}
		if len(offer.payload) != 96 {
			t.Fatalf("offer length %d, want 96", len(offer.payload))
		}
		nonce := append([]byte(nil), offer.payload[48:64]...)
		if err := pc.write(fConsumeReady, 2, nonce); err != nil {
			t.Fatalf("consume: %v", err)
		}
		consumed, err := pc.readUntil(fReadyConsumed)
		if err != nil {
			t.Fatalf("consumed: %v", err)
		}
		if string(consumed.payload) != string(nonce) {
			t.Fatal("READY_CONSUMED nonce mismatch")
		}
		out.consumed = true
		if err := pc.write(fShutdown, 0, nil); err != nil {
			t.Fatalf("shutdown: %v", err)
		}
		if err := waitSlicePipe(t, pipeErr); err != nil {
			t.Fatalf("provider: %v", err)
		}
	case errFrame.kind == fError:
		if len(errFrame.payload) != 24 {
			t.Fatalf("ERROR payload length %d, want 24", len(errFrame.payload))
		}
		out.code = errorCode(errFrame)
		out.retryable = errFrame.payload[2]
		out.stage = errFrame.payload[3]
		teardownAfterError(t, pc, pipeErr)
	default:
		t.Fatal("neither ERROR nor ARTIFACT_READY observed")
	}
	out.custody = helper.custody.calls
	assertStagingEmpty(t, h.stagingRoot)
	return out
}

// teardownAfterError sends SHUTDOWN and reads the provider until it closes the
// pipe. A concurrent reader keeps provider writes from blocking. Any frame after
// ERROR fails the case; ARTIFACT_READY is named separately because it is the
// unsafe outcome. A silent provider fails on timeout.
func teardownAfterError(t *testing.T, pc *pipeController, pipeErr <-chan error) {
	t.Helper()
	type drained struct {
		kinds []uint16
		err   error
	}
	done := make(chan drained, 1)
	go func() {
		var d drained
		for {
			f, err := pc.read()
			if err != nil {
				d.err = err
				break
			}
			d.kinds = append(d.kinds, f.kind)
		}
		done <- d
	}()
	if err := pc.write(fShutdown, 0, nil); err != nil {
		t.Fatalf("shutdown after ERROR: %v", err)
	}
	var d drained
	select {
	case d = <-done:
	case <-time.After(faultReadTimeout):
		t.Fatal("provider did not close the pipe within the bound after ERROR and SHUTDOWN")
	}
	for _, kind := range d.kinds {
		if kind == fArtifactReady {
			t.Errorf("ARTIFACT_READY sent after ERROR")
		} else {
			t.Errorf("unexpected provider frame kind=0x%04x after ERROR", kind)
		}
	}
	if !errors.Is(d.err, io.EOF) && !errors.Is(d.err, net.ErrClosed) {
		t.Errorf("unexpected read error after ERROR: %v", d.err)
	}
	select {
	case err := <-pipeErr:
		if err != nil {
			t.Errorf("unexpected provider error after ERROR: %v", err)
		}
	case <-time.After(faultReadTimeout):
		t.Fatal("provider did not return after the pipe closed")
	}
}

func assertFault(t *testing.T, got faultOutcome, want faultExpect) {
	t.Helper()
	if got.offered {
		t.Fatalf("artifact offered for execution; want ERROR code %d stage %d", want.code, want.stage)
	}
	if got.consumed {
		t.Fatal("fault run reached READY_CONSUMED")
	}
	if got.custody != 0 {
		t.Errorf("custody confirmations = %d, want 0", got.custody)
	}
	if got.code != want.code {
		t.Errorf("startup code = %d, want %d", got.code, want.code)
	}
	if got.stage != want.stage {
		t.Errorf("error stage = %d, want %d", got.stage, want.stage)
	}
	if got.retryable > 1 || (got.retryable == 1) != want.retryable {
		t.Errorf("retryable byte = %d, want retryable=%t", got.retryable, want.retryable)
	}
}

// countRequests counts every request that reaches the real service handler.
func countRequests(ev *faultEvidence) func(http.Handler) http.Handler {
	return func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			ev.reached.Add(1)
			next.ServeHTTP(w, r)
		})
	}
}

// targetFault applies build to target GETs only; other routes pass through.
func targetFault(build func(http.ResponseWriter, *http.Request) http.ResponseWriter) func(http.Handler) http.Handler {
	return func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.Method == http.MethodGet && strings.HasPrefix(r.URL.Path, faultTargetPrefix) {
				w = build(w, r)
			}
			next.ServeHTTP(w, r)
		})
	}
}

// targetGate decides from the real handler's first header write whether the
// response is an otherwise valid target: 200, signed octet-stream type and
// signed Content-Length. Replacement behaviour applies only when valid.
type targetGate struct {
	http.ResponseWriter
	seen  bool
	valid bool
}

func (g *targetGate) observe(code int) {
	if g.seen {
		return
	}
	g.seen = true
	g.valid = code == http.StatusOK &&
		g.Header().Get("Content-Type") == "application/octet-stream" &&
		g.Header().Get("Content-Length") == strconv.Itoa(len(slicePayload))
}

func (g *targetGate) WriteHeader(code int) {
	g.observe(code)
	g.ResponseWriter.WriteHeader(code)
}

// truncatingWriter forwards at most limit body bytes of a valid target, then aborts.
type truncatingWriter struct {
	targetGate
	limit, off int64
	applied    *atomic.Bool
}

func (w *truncatingWriter) Write(p []byte) (int, error) {
	w.observe(http.StatusOK)
	if !w.valid {
		return w.ResponseWriter.Write(p)
	}
	if keep := w.limit - w.off; int64(len(p)) > keep {
		if keep > 0 {
			n, _ := w.ResponseWriter.Write(p[:keep])
			w.off += int64(n)
		}
		w.applied.Store(true)
		flushFaultResponse(w.ResponseWriter)
		// Same abort the service uses for a short stream after headers.
		panic(http.ErrAbortHandler)
	}
	n, err := w.ResponseWriter.Write(p)
	w.off += int64(n)
	return n, err
}

// flipWriter flips one bit of the body byte at offset at of a valid target.
type flipWriter struct {
	targetGate
	at, off int64
	applied *atomic.Bool
	done    bool
}

func (w *flipWriter) Write(p []byte) (int, error) {
	w.observe(http.StatusOK)
	if w.valid && !w.done && w.at >= w.off && w.at < w.off+int64(len(p)) {
		q := append([]byte(nil), p...)
		q[w.at-w.off] ^= 0x01
		p = q
		w.done = true
		w.applied.Store(true)
	}
	n, err := w.ResponseWriter.Write(p)
	w.off += int64(len(p))
	return n, err
}

// stallWriter sends headers and one body byte of a valid target, then holds the
// body until the helper cancels the request (or a 20s safety cap elapses).
type stallWriter struct {
	targetGate
	ctx     context.Context
	applied *atomic.Bool
	started bool
}

func (w *stallWriter) Write(p []byte) (int, error) {
	w.observe(http.StatusOK)
	if !w.valid {
		return w.ResponseWriter.Write(p)
	}
	if len(p) == 0 {
		return 0, nil
	}
	if w.started {
		return 0, errFaultStalled
	}
	w.started = true
	w.applied.Store(true)
	n, err := w.ResponseWriter.Write(p[:1])
	if err != nil {
		return n, err
	}
	flushFaultResponse(w.ResponseWriter)
	select {
	case <-w.ctx.Done():
	case <-time.After(20 * time.Second):
	}
	return n, errFaultStalled
}

// mediaTypeWriter replaces the Content-Type of a valid target only. A response
// whose original type is already wrong is passed through untouched.
type mediaTypeWriter struct {
	targetGate
	value      string
	overridden bool
	applied    *atomic.Bool
}

func (w *mediaTypeWriter) WriteHeader(code int) {
	w.observe(code)
	w.override()
	w.ResponseWriter.WriteHeader(code)
}

func (w *mediaTypeWriter) Write(p []byte) (int, error) {
	w.observe(http.StatusOK)
	w.override()
	return w.ResponseWriter.Write(p)
}

func (w *mediaTypeWriter) override() {
	if w.valid && !w.overridden {
		w.overridden = true
		w.applied.Store(true)
		w.Header().Set("Content-Type", w.value)
	}
}

// timestampFault buffers the real timestamp response and flips one signed byte.
// Only a 200 response is changed.
func timestampFault(applied *atomic.Bool) func(http.Handler) http.Handler {
	return func(next http.Handler) http.Handler {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path != faultTimestampURL {
				next.ServeHTTP(w, r)
				return
			}
			rec := httptest.NewRecorder()
			next.ServeHTTP(rec, r)
			body := append([]byte(nil), rec.Body.Bytes()...)
			if rec.Code == http.StatusOK && flipSignedVersion(body) {
				applied.Store(true)
			}
			for k, v := range rec.Header() {
				w.Header()[k] = v
			}
			w.WriteHeader(rec.Code)
			_, _ = w.Write(body)
		})
	}
}

// flipSignedVersion changes the first digit of the signed "version" value. TUF
// canonical JSON sorts keys, so the signed version follows the nested meta map
// (whose "version" entries are snapshot/targets references). The last match is
// therefore the signed version. A length-preserving edit keeps the JSON valid,
// so the signature check fails before any reference is used.
func flipSignedVersion(body []byte) bool {
	key := []byte(`"version"`)
	i := bytes.LastIndex(body, key)
	if i < 0 {
		return false
	}
	for j := i + len(key); j < len(body); j++ {
		if body[j] >= '0' && body[j] <= '9' {
			body[j] = '0' + (body[j]-'0'+1)%10
			return true
		}
	}
	return false
}

func flushFaultResponse(w http.ResponseWriter) {
	if f, ok := w.(http.Flusher); ok {
		f.Flush()
	}
}

// newFaultHelper mirrors harness.newHelper with a chosen CA pool, request timeout,
// TUF root and enrolled trust store. Only the faulted trust input differs.
func (h *harness) newFaultHelper(caPool *x509.CertPool, timeout time.Duration, root []byte, rootID policy.MetadataIdentity, store policy.Store) *helperSide {
	t := h.t
	httpClient, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: h.origin, RootCAs: caPool, Timeout: timeout})
	if err != nil {
		t.Fatalf("NewHTTPClient: %v", err)
	}
	presenter := newFakePresenter()
	httpAuth, err := provisioner.NewHTTPV2Authenticator(provisioner.HTTPV2AuthConfig{
		HTTP: httpClient, Issuer: qaIssuer, Audience: qaAudience,
		DiscordClientID: qaAccount, RedirectURI: h.origin + "/v2/sessions/discord/callback",
		KeyStore: h.keyStore, Remembered: memRemembered{}, Presenter: presenter,
		HWID: func(context.Context) ([]byte, error) { return []byte("qa-disposable-hwid"), nil },
	})
	if err != nil {
		t.Fatalf("NewHTTPV2Authenticator: %v", err)
	}
	coordinator, err := provisioner.New(httpClient, httpAuth, provisioner.ShellTrust{
		StagingRoot: h.stagingRoot, Root: rootID, RootBytes: root, Host: hostForSlice(), Store: store,
	})
	if err != nil {
		t.Fatalf("New coordinator: %v", err)
	}
	custody := &fakeCustody{}
	authFunc := func(ctx context.Context, mode byte, remember bool) (provisioner.Session, []provisioner.Channel, error) {
		rb := byte(0)
		if remember {
			rb = 1
		}
		return httpAuth.Authenticate(ctx, provisioner.DeviceCredential{mode, rb})
	}
	return &helperSide{coordinator: coordinator, httpAuth: httpAuth, presenter: presenter, custody: custody, pipeClock: newPipeClock(), authFunc: authFunc}
}

// enrolledStore enrolls a separate trust store under the staging root. The name
// starts with "trust", so assertStagingEmpty skips it as it skips the harness store.
func (h *harness) enrolledStore(name string, root policy.MetadataIdentity) policy.Store {
	h.t.Helper()
	store := policy.Store{
		Path:  filepath.Join(h.stagingRoot, name, "state.json"),
		Clock: policy.SystemClock{},
		ClockPolicy: policy.ClockPolicy{
			Earliest: time.Now().Add(-time.Hour), Latest: time.Now().Add(72 * time.Hour), MaxRegression: 5 * time.Minute,
		},
		Timeout: 20 * time.Second,
	}
	if err := store.Enroll(context.Background(), policy.Test, root); err != nil {
		h.t.Fatalf("enroll alternate store: %v", err)
	}
	return store
}

// unrelatedCAPool returns a trust pool holding only a disposable CA that did not
// issue the service certificate.
func unrelatedCAPool(t *testing.T) *x509.CertPool {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	tmpl := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "disposable unrelated test CA"},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign,
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatal(err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatal(err)
	}
	pool := x509.NewCertPool()
	pool.AddCert(cert)
	return pool
}

// A header that announces a payload which never arrives must not read as a
// clean close: the post-ERROR teardown accepts only a clean close.
func TestPipeControllerRejectsHeaderWithoutPayload(t *testing.T) {
	server, client := net.Pipe()
	defer client.Close()
	go func() {
		header := make([]byte, pipeHeader)
		copy(header, pipeMagic)
		header[4] = pipeMajor
		binary.LittleEndian.PutUint16(header[6:8], uint16(fArtifactReady))
		binary.LittleEndian.PutUint32(header[12:16], 1)
		binary.LittleEndian.PutUint32(header[20:24], 96)
		_, _ = server.Write(header)
		_ = server.Close()
	}()
	_ = client.SetDeadline(time.Now().Add(5 * time.Second))
	_, err := newPipeController(client).read()
	if err == nil || errors.Is(err, io.EOF) || errors.Is(err, net.ErrClosed) {
		t.Fatalf("truncated frame read as clean close: %v", err)
	}
}
