package service_test

import (
	"context"
	"errors"
	"io"
	"strconv"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestV2DeliveryUsesNewerGrantAtResponseStart(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(false, "new")
	_, in := newReleaseFixture(t).activate(h, "")
	h.repo.beforeV2Guard = func() {
		h.repo.beforeV2Guard = nil
		h.discord.roles[qaAccount] = []string{"1"}
		checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 200, "", 0)
	}
	w := h.protected("GET", releasePath(in), "", s.AccessToken)
	checkV2Wire(t, w, 403, "forbidden", 401)
	if w.Header().Get("Content-Length") != "" {
		t.Fatal("denial leaked artifact length")
	}
}

func TestV2DeliveryRechecksBearerExpiryAtResponseStart(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(false, "new")
	_, in := newReleaseFixture(t).activate(h, "")
	h.repo.beforeV2Guard = func() {
		h.repo.beforeV2Guard = nil
		n := 300
		h.clock.set(&n, &n)
	}
	checkV2Wire(t, h.protected("GET", releasePath(in), "", s.AccessToken), 401, "unauthenticated", 302)
}

func TestV2DeliveryRejectsDisabledAccountWithoutArtifactBytes(t *testing.T) {
	h := newAuthTest(t)
	user := h.issueSession(false, "new")
	_, in := newReleaseFixture(t).activate(h, "")

	allowed := h.protected("GET", releasePath(in), "", user.AccessToken)
	checkV2Wire(t, allowed, 200, "", 0)
	if allowed.Body.String() != inventoryImage {
		t.Fatal("authorized delivery did not return the accepted artifact")
	}

	admin := h.issueSession(false, "admin")
	checkV2Wire(t, h.protected("POST", qaAdmin+"disable", qaReason, admin.AccessToken), 204, "", 0)

	denied := h.protected("GET", releasePath(in), "", user.AccessToken)
	checkV2Wire(t, denied, 401, "unauthenticated", 302)
	response := denied.Result()
	defer response.Body.Close()
	responseBody, err := io.ReadAll(response.Body)
	if err != nil {
		t.Fatalf("read disabled-account response body: %v", err)
	}
	requestID := response.Header.Get("X-Request-ID")
	if got, want := string(responseBody), jsonText(map[string]string{"error": "unauthenticated", "requestId": requestID}); got != want {
		t.Fatalf("disabled-account response differs from the frozen protected 401: %q", got)
	}
	contentLengths := response.Header.Values("Content-Length")
	if len(contentLengths) > 1 {
		t.Fatalf("disabled-account response has duplicate Content-Length values: %q", contentLengths)
	}
	if len(contentLengths) == 1 {
		if contentLengths[0] == "" {
			t.Fatal("disabled-account response has an empty Content-Length value")
		}
		if contentLengths[0] != strconv.Itoa(len(responseBody)) {
			t.Fatalf("disabled-account Content-Length %q does not match response body length %d", contentLengths[0], len(responseBody))
		}
	}
	if strings.Contains(string(responseBody), inventoryImage) {
		t.Fatal("disabled-account response body contained fixture artifact bytes")
	}
	for name, values := range response.Header {
		if strings.Contains(name, inventoryImage) {
			t.Fatal("disabled-account response header name contained fixture artifact bytes")
		}
		for _, value := range values {
			if strings.Contains(value, inventoryImage) {
				t.Fatal("disabled-account response header value contained fixture artifact bytes")
			}
		}
	}

	matches := 0
	for _, record := range h.repo.audit.Image().Records {
		event := record.DiscordAudit
		if event.RequestID == requestID {
			if event.Action != "bearer.authorization" || event.Outcome != "deny" || event.Reason != "invalidated" {
				t.Fatalf("request %s has unexpected authorization audit event: %+v", requestID, event)
			}
			matches++
		}
	}
	if matches != 1 {
		t.Fatalf("disabled-account response request ID matched %d in-memory audit events, want exactly one", matches)
	}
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
	flow, err := svc.NewDiscordV2QAWithTime(h.cfg, h.repo, h.discord, h.transport, func() (time.Time, time.Time, time.Duration, bool) {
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
