package service_test

import (
	"context"
	"net/http"
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

// Each allow transition takes one qualified sample for its liveness decision and
// stamps its row with that same sample. The tests below make the sample that would
// stamp the row report a time past the claim cutoff, while the sample before it
// is in window. Before the fix the row carried the late time; after it no allow
// row exists with a time at or after the cutoff.

// requireAllowRowsBeforeCutoff fails if any committed allow row for the action
// has an event time at or after the claim's expiry cutoff, and returns the rows.
func (h *browserTest) requireAllowRowsBeforeCutoff(t *testing.T, c *testClaim, action, reason string) []svc.DiscordAudit {
	t.Helper()
	h.repo.mu.Lock()
	cutoff := h.repo.browser[c.ID].ExpiresAt
	h.repo.mu.Unlock()
	rows := h.confirmRows(action, "allow", reason)
	for _, row := range rows {
		if !row.At.Before(cutoff) {
			t.Fatalf("%s/%s allow row is at %s, at or after the claim cutoff %s", action, reason, row.At, cutoff)
		}
	}
	return rows
}

func TestDiscordBrowserLocalConfirmSecondSampleAfterExpiryCommitsNoAllowRow(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, http.StatusSeeOther)
	h.callback(c, "first", c.cookie)
	h.clock.pastExpiryOnSample(2)
	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
	if n := len(h.requireAllowRowsBeforeCutoff(t, c, "discord.confirm", "confirmed")); n != 1 {
		t.Fatalf("local confirmation committed %d success rows, want 1 in window", n)
	}
}

func TestDiscordBrowserApprovalSecondSampleAfterExpiryCommitsNoAllowRow(t *testing.T) {
	h := newBrowserTest(t, false)
	c := h.create(qaStartCode, qaConfirmCode)
	h.bind(c, c.start, http.StatusSeeOther)
	h.callback(c, "first", c.cookie)
	h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
	h.check(h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), ""), http.StatusAccepted)
	c.token = h.view(c.cookie, qaAccount)
	// The first browser pass only resolves the account and hands over to a second
	// pass, which takes the liveness sample. The allow stamp is the sample after it.
	h.clock.pastExpiryOnSample(3)
	h.check(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie), http.StatusNoContent)
	if n := len(h.requireAllowRowsBeforeCutoff(t, c, "discord.confirm", "approved")); n != 1 {
		t.Fatalf("approval committed %d success rows, want 1 in window", n)
	}
}

func TestDiscordPollWinnerClaimedRowSecondSampleAfterExpiryCommitsNoAllowRow(t *testing.T) {
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.available()
	h.clock.pastExpiryOnSample(2)
	h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	if n := len(h.requireAllowRowsBeforeCutoff(t, c, "discord.poll", "claimed")); n != 1 {
		t.Fatalf("winning poll committed %d claimed rows, want 1 in window", n)
	}
}

func TestDiscordPollIdentityRowSecondSampleAfterExpiryCommitsNoAllowRow(t *testing.T) {
	h := newBrowserTest(t, false)
	h.repo.requireDiscordAudit = true
	c := h.available()
	identify := h.discord.identify
	// The sample taken by the identity write is the next one after this lookup.
	// Its audit stamp is the sample after that, which reports past expiry.
	h.discord.identify = func(ctx context.Context, token string) (svc.DiscordIdentity, error) {
		h.clock.pastExpiryOnSample(2)
		return identify(ctx, token)
	}
	h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "")
	if n := len(h.requireAllowRowsBeforeCutoff(t, c, "discord.provider", "identity_verified")); n != 1 {
		t.Fatalf("verified identity committed %d rows, want 1 in window", n)
	}
}
