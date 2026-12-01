package service_test

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestHTTPV2DefaultColdStartupFitsSixDeliveryUnits(t *testing.T) {
	f := setup(t)
	live := f.login(t, false)
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("cold-start-artifact")
	h := (&svc.Server{Identity: f.identity, Inventory: inv}).FixtureHandler()
	for _, path := range []string{
		"/v2/me",
		"/v1/releases/metadata/timestamp.json",
		"/v1/releases/metadata/1.snapshot.json",
		"/v1/releases/metadata/1.targets.json",
		"/v1/releases/metadata/1.beta.json",
		"/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe",
	} {
		w := request(t.Context(), h, http.MethodGet, path, "", live.AccessToken, "198.51.100.10")
		expectStatus(t, w, 200)
		if path == "/v2/me" {
			var me struct {
				Account, Device string
				Entitlements    []svc.Channel
				ExpiresAt       time.Time
			}
			if err := json.Unmarshal(w.Body.Bytes(), &me); err != nil || me.Account == "" || me.Device == "" || len(me.Entitlements) == 0 || me.ExpiresAt.IsZero() {
				t.Fatalf("/v2/me did not return the V2 account/device/grant shape: %v", err)
			}
		}
	}
}

func TestHTTPV2AbusiveMissBucketIsIsolatedAndRejectedDeliveryHasNoArtifactBytes(t *testing.T) {
	f := setup(t)
	first := f.login(t, false)
	secondInput := loginRequest(issueChallenge(t, f), secondDevice(t, f, "customer-role"), "second-signal")
	secondInput.Code = "other-code"
	second, err := f.identity.Login(t.Context(), secondInput)
	if err != nil {
		t.Fatal(err)
	}
	inv := &inventory{channel: svc.Stable}
	inv.makeBlob("secret-artifact-content")
	app := &svc.Server{Identity: f.identity, Inventory: inv}
	h := publicV1Handler(app)
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	for i := 0; i < 96; i++ {
		r := httptest.NewRequest("GET", target, nil)
		r.RemoteAddr = "198.51.100.11:10000"
		r.Header.Set("Authorization", "Bearer invalid-token")
		r.Header.Set("X-Forwarded-For", fmt.Sprintf("203.0.113.%d", i+1))
		w := httptest.NewRecorder()
		h.ServeHTTP(w, r)
		expectStatus(t, w, 401)
	}
	r := httptest.NewRequest("GET", target, nil)
	r.RemoteAddr = "198.51.100.11:10000"
	r.Header.Set("Authorization", "Bearer invalid-token")
	r.Header.Set("X-Forwarded-For", "192.0.2.200")
	denied := httptest.NewRecorder()
	h.ServeHTTP(denied, r)
	expectStatus(t, denied, 429)
	if strings.Contains(denied.Body.String(), "secret-artifact-content") {
		t.Fatal("rejected delivery returned artifact bytes")
	}
	// The same immediate peer can still use a valid identity's distinct delivery buckets.
	expectStatus(t, request(t.Context(), h, "GET", target, "", first.AccessToken, "198.51.100.11"), 200)
	// A different source/account also remains independent of the abusive miss bucket.
	w := request(t.Context(), h, "GET", target, "", second.AccessToken, "198.51.100.12")
	expectStatus(t, w, 200)
}

func TestHTTPV2RootTerminal404ConsumesFinalAccountUnitAndF01RejectionIsAtomic(t *testing.T) {
	f := setup(t)
	hot := f.login(t, false)
	otherInput := loginRequest(issueChallenge(t, f), secondDevice(t, f, "customer-role"), "other-signal")
	otherInput.Code = "other-code"
	other, err := f.identity.Login(t.Context(), otherInput)
	if err != nil {
		t.Fatal(err)
	}
	inv := &rootMissInventory{inventory: &inventory{channel: svc.Stable}}
	inv.makeBlob("artifact-for-account-b")
	h := publicV1Handler(&svc.Server{Identity: f.identity, Inventory: inv})
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	for i := 0; i < 31; i++ {
		expectStatus(t, request(t.Context(), h, "GET", target, "", hot.AccessToken, "198.51.100.20"), 200)
	}
	// A syntactically valid versioned root attempt is charged even when inventory returns terminal 404.
	expectStatus(t, request(t.Context(), h, "GET", "/v1/releases/metadata/999.root.json", "", hot.AccessToken, "198.51.100.20"), 404)
	denied := request(t.Context(), h, "GET", target, "", hot.AccessToken, "198.51.100.21")
	expectStatus(t, denied, 429)
	if strings.Contains(denied.Body.String(), "artifact-for-account-b") {
		t.Fatal("rejected delivery returned artifact bytes")
	}
	// Rejection at the exhausted account dimension did not debit shared capacity.
	expectStatus(t, request(t.Context(), h, "GET", target, "", other.AccessToken, "198.51.100.22"), 200)
}

type heldBody struct {
	started chan struct{}
	release chan struct{}
	entered atomic.Bool
}

func (b *heldBody) Read(p []byte) (int, error) {
	if b.entered.CompareAndSwap(false, true) {
		close(b.started)
	}
	<-b.release
	return 0, io.EOF
}
func (*heldBody) Close() error { return nil }

func TestHTTPAuthSourceCannotOccupyAllEightSlots(t *testing.T) {
	f := setup(t)
	app := &svc.Server{Identity: f.identity, Config: svc.ServerConfig{LoginInFlight: 8}}
	h := app.FixtureHandler()
	bodies := []*heldBody{{started: make(chan struct{}), release: make(chan struct{})}, {started: make(chan struct{}), release: make(chan struct{})}, {started: make(chan struct{}), release: make(chan struct{})}}
	responses := make([]chan int, len(bodies))
	for i, b := range bodies {
		responses[i] = make(chan int, 1)
		r := httptest.NewRequest("POST", "/v2/device/challenges", b).WithContext(t.Context())
		r.RemoteAddr = "198.51.100.30:10000"
		go func(index int, req *http.Request) {
			w := httptest.NewRecorder()
			h.ServeHTTP(w, req)
			responses[index] <- w.Code
		}(i, r)
		if i < 2 {
			receive(t, b.started)
		}
	}
	select {
	case <-bodies[2].started:
		t.Fatal("one source entered more than two auth operations")
	case <-time.After(50 * time.Millisecond):
	}
	close(bodies[0].release)
	if got := receive(t, responses[0]); got != 201 {
		t.Fatalf("first auth status %d", got)
	}
	receive(t, bodies[2].started)
	close(bodies[1].release)
	close(bodies[2].release)
	if got := receive(t, responses[1]); got != 201 {
		t.Fatalf("second auth status %d", got)
	}
	if got := receive(t, responses[2]); got != 201 {
		t.Fatalf("third auth status %d", got)
	}
}

func TestHTTPDeliveryAccountCannotOccupyAllEightSlots(t *testing.T) {
	f := setup(t)
	live := f.login(t, false)
	inv := &inventory{channel: svc.Stable}
	inv.makeBlob("delivery-cap-body")
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"
	app := &svc.Server{Identity: f.identity, Inventory: inv}
	h := publicV1Handler(app)
	entered := make(chan struct{}, 4)
	release := make(chan struct{})
	var calls atomic.Int32
	f.provider.check = func(ctx context.Context, _ string) error {
		n := calls.Add(1)
		if n <= 2 {
			entered <- struct{}{}
			select {
			case <-release:
			case <-ctx.Done():
				return ctx.Err()
			}
		}
		return nil
	}
	responses := make(chan int, 3)
	for i := 0; i < 3; i++ {
		source := fmt.Sprintf("198.51.100.%d", 40+i)
		go func(source string) {
			responses <- request(t.Context(), h, "GET", target, "", live.AccessToken, source).Code
		}(source)
	}
	receive(t, entered)
	receive(t, entered)
	select {
	case <-entered:
		t.Fatal("one account entered more than two delivery operations")
	case <-time.After(50 * time.Millisecond):
	}
	close(release)
	for i := 0; i < 3; i++ {
		if got := receive(t, responses); got != 200 {
			t.Fatalf("delivery status %d", got)
		}
	}
}

type rootMissInventory struct{ *inventory }

func (i *rootMissInventory) Snapshot(context.Context) (svc.InventorySnapshot, error) { return i, nil }

func (i *rootMissInventory) Metadata(ctx context.Context, key string) (svc.InventoryBlob, error) {
	if key == "999.root.json" {
		return svc.InventoryBlob{}, svc.ErrNotFound
	}
	return i.inventory.Metadata(ctx, key)
}
