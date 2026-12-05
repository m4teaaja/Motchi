package service_test

import (
	"net/http"
	"sync"
	"testing"
)

// The in-memory repository below enforces the steward amendment's rule that a
// changed claim must carry an audit row (requireDiscordAudit). The durable
// PostgreSQL tests in postgres_discord_poll_integration_test.go are authoritative
// for these rows; these tests pin the same poll tuples at the flow level.

// auditLen counts the committed in-memory browser audit rows.
func (h *browserTest) auditLen() int {
	h.repo.mu.Lock()
	defer h.repo.mu.Unlock()
	return len(h.repo.browserLog)
}

// TestDiscordPollWinnerAuditsClaimAndVerifiedIdentity: the winning helper poll
// commits discord.poll/allow/claimed (C->C) before redemption, and the identity
// stored by that same poll commits discord.provider/allow/identity_verified (D->C).
func TestDiscordPollWinnerAuditsClaimAndVerifiedIdentity(t *testing.T) {
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.available()

	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	h.check(w, 202)
	if h.tokenCalls.Load() != 1 || h.identityCalls.Load() != 1 {
		t.Fatalf("winning poll made %d redemptions and %d identity lookups, want 1 and 1", h.tokenCalls.Load(), h.identityCalls.Load())
	}
	h.phase(c, "awaiting_approval")

	claimed := h.confirmRows("discord.poll", "allow", "claimed")
	if len(claimed) != 1 || claimed[0].RequestID != w.Header().Get("X-Request-ID") || claimed[0].Actor != claimSubjectHex(c.ID) || claimed[0].Subject != claimSubjectHex(c.ID) {
		t.Fatalf("claimed rows = %+v, want one C->C row joined to request %q", claimed, w.Header().Get("X-Request-ID"))
	}
	identity := h.confirmRows("discord.provider", "allow", "identity_verified")
	if len(identity) != 1 || identity[0].RequestID != w.Header().Get("X-Request-ID") || identity[0].Actor != h.decisionActorHex(c, qaAccount) || identity[0].Subject != claimSubjectHex(c.ID) {
		t.Fatalf("identity rows = %+v, want one D->C row joined to request %q", identity, w.Header().Get("X-Request-ID"))
	}
}

// TestDiscordPollPostApprovalWinnerAuditsIssuing: the winning post-approval poll
// commits discord.poll/allow/issuing (D->C) before membership work starts.
//
// BLOCKED (package 3, issuing row): see the note on
// TestDurablePollIssuingFailureRunsNoMembershipOrCredentials.
func TestDiscordPollPostApprovalWinnerAuditsIssuing(t *testing.T) {
	t.Skip("BLOCKED: the discord.poll issuing row needs a steward update of the policy golden and two existing expectations (docs/handoffs/S07.md)")
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.approved(nil)

	w := h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	h.check(w, 201)
	if h.memberCalls.Load() != 1 {
		t.Fatalf("post-approval winner made %d membership calls, want 1", h.memberCalls.Load())
	}
	rows := h.confirmRows("discord.poll", "allow", "issuing")
	if len(rows) != 1 || rows[0].RequestID != w.Header().Get("X-Request-ID") || rows[0].Actor != h.decisionActorHex(c, qaAccount) || rows[0].Subject != claimSubjectHex(c.ID) {
		t.Fatalf("issuing rows = %+v, want one D->C row joined to request %q", rows, w.Header().Get("X-Request-ID"))
	}
	h.issued(w, c, qaAccount, false)
}

// TestDiscordPollWaitingPollsWriteNoRows: a poll that waits for confirmation or
// approval returns empty 202 and creates no audit row, and a rejected start
// quota creates none either.
func TestDiscordPollWaitingPollsWriteNoRows(t *testing.T) {
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, 303)
	h.callback(c, "waiting", c.cookie)
	before := h.auditLen()
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 202)
	if h.auditLen() != before {
		t.Fatal("waiting poll before local confirmation created a durable row")
	}

	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), 200)
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 202)
	h.phase(c, "awaiting_approval")
	before = h.auditLen()
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), 202)
	if h.auditLen() != before {
		t.Fatal("waiting poll during approval created a durable row")
	}

	before = h.auditLen()
	sameSource := func(r *http.Request) {
		r.RemoteAddr = "192.0.2.111:1234"
		r.Header.Set("X-Forwarded-For", "198.51.100.77")
	}
	for range 12 {
		h.check(h.request("GET", qaStart, "", "", sameSource), 200)
	}
	h.check(h.request("GET", qaStart, "", "", sameSource), 429)
	if h.auditLen() != before {
		t.Fatal("quota rejection or unauthenticated browser starts created a durable row")
	}
}

// TestDiscordPollConcurrentWinnerIsSingle: overlapping polls for one available
// claim perform exactly one provider exchange and commit exactly one claimed row.
func TestDiscordPollConcurrentWinnerIsSingle(t *testing.T) {
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.available()
	const attempts = 6
	statuses := make(chan int, attempts)
	start := make(chan struct{})
	var wg sync.WaitGroup
	body := jsonText(h.proof(c, nil, false))
	for range attempts {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			statuses <- h.request("POST", qaPoll, body, "").Code
		}()
	}
	close(start)
	wg.Wait()
	close(statuses)
	for code := range statuses {
		if code != http.StatusAccepted && code != http.StatusUnauthorized {
			t.Fatalf("overlapping poll returned status %d, want 202 or 401", code)
		}
	}
	if n := h.tokenCalls.Load(); n != 1 {
		t.Fatalf("overlapping polls made %d provider exchanges, want 1", n)
	}
	if rows := h.confirmRows("discord.poll", "allow", "claimed"); len(rows) != 1 {
		t.Fatalf("overlapping polls committed %d claimed rows, want 1", len(rows))
	}
}
