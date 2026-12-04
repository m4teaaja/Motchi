package http_test

import (
	"reflect"
	"testing"
)

func TestV2DiscordExpiryCleanupGolden(t *testing.T) {
	var golden struct {
		Version               int
		CleanupEvent          discordStartAuditTuple
		ErrorCleanupEvents    []struct{ Caller, Action, Outcome, Reason string }
		AcceptedTimeAdvance   *bool
		FailedSampleTimestamp string
		NoOpClaims            []string
		Outcomes              []struct{ Name, Phase, Audit, Flow, CachedCode string }
	}
	v2Fixtures(t, "discord-expiry-cleanup-v1", &golden)
	if golden.Version != 1 || golden.AcceptedTimeAdvance == nil || *golden.AcceptedTimeAdvance {
		t.Fatal("expiry cleanup must be version 1 and must not advance accepted time")
	}
	if golden.CleanupEvent != (discordStartAuditTuple{"discord.cleanup", "deny", "expired"}) {
		t.Fatalf("cleanup event = %+v", golden.CleanupEvent)
	}
	wantErrorEvents := []struct{ Caller, Action, Outcome, Reason string }{
		{"flow_closed", "discord.cleanup", "deny", "flow_closed"},
		{"exchange_failure", "discord.cleanup", "deny", "exchange_failed"},
		{"lane_refusal", "discord.cleanup", "deny", "lane_refused"},
		{"issuance_failure", "discord.cleanup", "deny", "issuance_failed"},
		{"failed_deny_commit", "discord.cleanup", "deny", "deny_commit_failed"},
	}
	if !reflect.DeepEqual(golden.ErrorCleanupEvents, wantErrorEvents) {
		t.Fatalf("error cleanup events = %+v, want %+v", golden.ErrorCleanupEvents, wantErrorEvents)
	}
	if golden.FailedSampleTimestamp != "last_qualified_utc" {
		t.Fatalf("failed-sample timestamp = %q", golden.FailedSampleTimestamp)
	}
	if !reflect.DeepEqual(golden.NoOpClaims, []string{"missing", "foreign_epoch", "terminal"}) {
		t.Fatalf("no-op claims = %v", golden.NoOpClaims)
	}
	want := []struct{ Name, Phase, Audit, Flow, CachedCode string }{
		{"success", "terminal_committed", "one_cleanup_event", "open", "removed"},
		{"no_op", "unchanged", "no_event", "open", "unchanged"},
		{"audit_failure", "unchanged", "denial_preserved_or_fenced", "fenced_until_restart", "discarded"},
	}
	if !reflect.DeepEqual(golden.Outcomes, want) {
		t.Fatalf("cleanup outcomes = %+v, want %+v", golden.Outcomes, want)
	}
}
