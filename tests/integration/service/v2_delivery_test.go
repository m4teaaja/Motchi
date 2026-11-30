package service_test

import (
	"context"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestV2DeliveryRechecksFinalGrantAndSnapshot(t *testing.T) {
	for _, tc := range []struct {
		name, code string
		status     int
		startup    int
	}{
		{"valid", "", 200, 0},
		{"role-downgrade-during-spool", "forbidden", 403, 401},
		{"newer-grant-at-response-start", "forbidden", 403, 401},
		{"bearer-expired-at-response-start", "unauthenticated", 401, 302},
		{"bearer-revoked-at-response-start", "unauthenticated", 401, 302},
		{"snapshot-changed-at-response-start", "not_ready", 503, 602},
		{"tampered-bytes", "not_ready", 503, 602},
		{"short-spool", "not_ready", 503, 602},
	} {
		t.Run(tc.name, func(t *testing.T) {
			h := newAuthTest(t)
			s := h.issueSession(false, "new")
			inv := &inventory{channel: svc.Dev}
			const exact = "exact fixture runtime"
			inv.makeBlob(exact)
			switch tc.name {
			case "role-downgrade-during-spool":
				open := inv.blob.Open
				inv.blob.Open = func(ctx context.Context) (io.ReadCloser, error) {
					h.discord.roles[qaAccount] = []string{"1"}
					return open(ctx)
				}
			case "newer-grant-at-response-start":
				inv.beforeCommit = func() {
					h.discord.roles[qaAccount] = []string{"1"}
					checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 200, "", 0)
				}
			case "bearer-expired-at-response-start":
				inv.beforeCommit = func() {
					n := 300
					h.clock.set(&n, &n)
				}
			case "bearer-revoked-at-response-start":
				inv.beforeCommit = func() {
					checkV2Wire(t, h.protected("DELETE", qaCurrent, "", s.AccessToken), 204, "", 0)
				}
			case "snapshot-changed-at-response-start":
				inv.beforeCommit = func() { inv.active.Store(false) }
			case "tampered-bytes", "short-spool":
				bytes := strings.Repeat("x", len(exact))
				if tc.name == "short-spool" {
					bytes = bytes[1:]
				}
				inv.blob.Open = func(context.Context) (io.ReadCloser, error) {
					return io.NopCloser(strings.NewReader(bytes)), nil
				}
			}
			h.server.Inventory = inv
			w := h.protected("GET", "/v1/releases/targets/"+inv.blob.SHA256+".motchi.exe", "", s.AccessToken)
			checkV2Wire(t, w, tc.status, tc.code, tc.startup)
			if tc.status == 200 {
				if w.Body.String() != exact || w.Header().Get("Content-Length") != "21" {
					t.Fatal("response did not preserve the signed length and exact bytes")
				}
			} else if w.Header().Get("Content-Length") != "" || strings.Contains(w.Body.String(), exact) {
				t.Fatal("denied response included artifact data or length")
			}
		})
	}
}

type brokenV2Consumer struct{ *httptest.ResponseRecorder }

func (w brokenV2Consumer) Write(b []byte) (int, error) {
	if n, _ := w.ResponseRecorder.Write(b[:min(4, len(b))]); n != 0 {
		return n, io.ErrClosedPipe
	}
	return 0, io.ErrClosedPipe
}

func TestV2DeliveryAbortsAfterHeadersWithoutAppendingError(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(false, "new")
	inv := &inventory{channel: svc.Stable}
	inv.makeBlob("exact known fixture")
	h.server.Inventory = inv
	r, w := h.req("GET", "/v1/releases/targets/"+inv.blob.SHA256+".motchi.exe", "", "", v2Authorization(s.AccessToken))
	defer func() {
		if recovered := recover(); recovered != http.ErrAbortHandler {
			t.Fatalf("short protected response did not abort, recovered %v", recovered)
		}
		if w.Code != 200 || w.Body.String() != "exac" || w.Header().Get("Content-Length") != "19" {
			t.Fatal("short response appended data or changed frozen headers")
		}
	}()
	h.server.Handler().ServeHTTP(brokenV2Consumer{w}, r)
}

func TestV2AccessUsesBothClockCutoffs(t *testing.T) {
	for _, tc := range []struct {
		name      string
		utc, mono int
	}{{"absolute", 300, 299}, {"elapsed", 299, 300}} {
		t.Run(tc.name, func(t *testing.T) {
			h := newAuthTest(t)
			s := h.issueSession(true, "new")
			h.clock.set(&tc.utc, &tc.mono)
			checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 401, "unauthenticated", 302)
		})
	}
}

func TestV2RefreshUsesQualifiedUpperClockBoundAfterRestart(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	if err := h.flow.Close(t.Context()); err != nil {
		t.Fatal(err)
	}
	const thirtyDays = 30 * 24 * time.Hour
	lower, upper := qaUTC.Add(thirtyDays-time.Second), qaUTC.Add(thirtyDays)
	flow, err := svc.NewDiscordV2WithTime(h.cfg, h.repo, h.discord, h.transport, func() (time.Time, time.Time, time.Duration, bool) {
		return lower, upper, 0, true
	})
	if err != nil {
		t.Fatal(err)
	}
	h.flow, h.server.DiscordV2 = flow, flow
	checkV2Wire(t, h.refresh(s.RefreshToken), 401, "authentication_failed", 301)
}

func TestV2UnreconciledStoreBlocksRestartAuthorization(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	h.restart(10, true)
	h.repo.v2Unreconciled = true
	checkV2Wire(t, h.refresh(s.RefreshToken), 503, "refresh_not_committed", 602)
	checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 503, "not_ready", 602)
	h.repo.v2Unreconciled = false
	checkV2Wire(t, h.refresh(s.RefreshToken), 200, "", 0)
}

func TestV2RefreshTerminationDuringProviderWork(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	body := h.refreshBody(s.RefreshToken, qaDeviceKey(false))
	h.discord.check = func(ctx context.Context, _ string) error {
		expired := 120
		h.clock.set(nil, &expired)
		<-ctx.Done()
		return errors.New("fixture provider canceled")
	}
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 401, "authentication_failed", 301)
	h.discord.check = nil
	checkV2Wire(t, h.refresh(s.RefreshToken), 200, "", 0)
}
