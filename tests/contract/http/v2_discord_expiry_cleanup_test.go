package http_test

import (
	"reflect"
	"testing"
)

func TestV2DiscordExpiryCleanupGolden(t *testing.T) {
	var golden struct {
		Version               int
		CleanupEvent          discordStartAuditTuple
		ExpiryPollDenial      discordStartAuditTuple
		ErrorCleanupEvents    []struct{ Caller, Action, Outcome, Reason string }
		DenialPreservation    struct{ Scope, BeforeVisitor, ProvenPreCommitFailure, UncertainCommit string }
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
	if golden.ExpiryPollDenial != (discordStartAuditTuple{"discord.poll", "deny", "spent_or_expired"}) {
		t.Fatalf("expiry poll denial = %+v", golden.ExpiryPollDenial)
	}
	wantErrorEvents := []struct{ Caller, Action, Outcome, Reason string }{
		{"flow_closed", "discord.cleanup", "deny", "flow_closed"},
		{"clock_failure", "discord.cleanup", "deny", "clock_unavailable"},
		{"exchange_processing", "discord.cleanup", "deny", "exchange_processing"},
		{"lane_refusal", "discord.cleanup", "deny", "lane_refused"},
		{"issuance_processing", "discord.cleanup", "deny", "issuance_processing"},
		{"request_termination", "discord.cleanup", "deny", "request_termination"},
	}
	if !reflect.DeepEqual(golden.ErrorCleanupEvents, wantErrorEvents) {
		t.Fatalf("error cleanup events = %+v, want %+v", golden.ErrorCleanupEvents, wantErrorEvents)
	}
	if golden.FailedSampleTimestamp != "last_qualified_utc" {
		t.Fatalf("failed-sample timestamp = %q", golden.FailedSampleTimestamp)
	}
	wantPreservation := struct{ Scope, BeforeVisitor, ProvenPreCommitFailure, UncertainCommit string }{
		"staged_denial_only", "flow_fenced_code_discarded_no_journal_record",
		"durable_credentials_may_remain_but_are_unusable_through_this_flow",
		"durable_claim_and_audit_may_have_committed_flow_remains_fenced_until_reconciliation",
	}
	if golden.DenialPreservation != wantPreservation {
		t.Fatalf("denial preservation = %+v", golden.DenialPreservation)
	}
	if !reflect.DeepEqual(golden.NoOpClaims, []string{"missing", "foreign_epoch", "terminal"}) {
		t.Fatalf("no-op claims = %v", golden.NoOpClaims)
	}
	want := []struct{ Name, Phase, Audit, Flow, CachedCode string }{
		{"success", "terminal_committed", "one_cleanup_event", "open", "removed"},
		{"no_op", "unchanged", "no_event", "open", "unchanged"},
		{"cleanup_failure", "unchanged_or_uncertain", "staged_denial_preserved_only_if_visitor_ran", "fenced_until_reconciliation", "discarded"},
	}
	if !reflect.DeepEqual(golden.Outcomes, want) {
		t.Fatalf("cleanup outcomes = %+v, want %+v", golden.Outcomes, want)
	}
}
