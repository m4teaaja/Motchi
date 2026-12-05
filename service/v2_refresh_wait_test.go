package service

import (
	"errors"
	"testing"
	"time"
)

// A fenced clock leaves no remaining lifetime, but it is not an elapsed cutoff:
// the refresh refusal while waiting for a lane must stay retryable.
func TestRefreshWaitRefusalSeparatesExpiryFromFence(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	claim := func(expires time.Time) *DiscordClaim {
		return &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: expires}, Epoch: "epoch", MonoUntil: time.Minute}
	}
	flow := &DiscordV2{epoch: "epoch", qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	if err := flow.refreshWaitRefusal(claim(now)); !errors.Is(err, ErrUnauth) {
		t.Fatalf("elapsed cutoff = %v, want ErrUnauth", err)
	}
	// The clock source stops qualifying, as after a detected regression.
	flow.qualifiedTime = func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, false }
	var api *APIError
	if err := flow.refreshWaitRefusal(claim(now.Add(time.Minute))); !errors.As(err, &api) || api.Code != "refresh_not_committed" {
		t.Fatalf("fenced clock = %v, want refresh_not_committed", err)
	}
}
