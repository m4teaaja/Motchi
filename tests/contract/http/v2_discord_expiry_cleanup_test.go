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
		FailedPollCleanup     string
		ErrorCleanupSemantics struct{ Reasons, EventCondition, CommittedDenialOrIssuance, CommittedIssuanceCheckpointFailure, FlowAfterSuccessOrNoOp string }
		ErrorCleanupAttempts  []struct{ Caller, Reason string }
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
	if golden.FailedPollCleanup != "committed_transition_event_requires_terminalization; rolled_back_cleanup_denial_may_be_recovered_from_journal_while_claim_remains_nonterminal_and_proves_only_an_attempt" {
		t.Fatalf("failed poll cleanup = %q", golden.FailedPollCleanup)
	}
	wantSemantics := struct{ Reasons, EventCondition, CommittedDenialOrIssuance, CommittedIssuanceCheckpointFailure, FlowAfterSuccessOrNoOp string }{
		"attempt_categories", "committed_transition_event_requires_same_transaction_to_terminalize_matching_nonterminal_claim; recovered_denial_after_rollback_proves_only_attempt_and_claim_may_remain_nonterminal; timer_reason_is_observed_expired_flow_closed_or_clock_unavailable",
		"later_cleanup_noop_no_event", "may_fence_store_before_cleanup_no_event",
		"may_be_open_or_already_fenced_by_clock_failure",
	}
	if golden.ErrorCleanupSemantics != wantSemantics {
		t.Fatalf("error cleanup semantics = %+v", golden.ErrorCleanupSemantics)
	}
	wantAttempts := []struct{ Caller, Reason string }{
		{"flow_closed", "flow_closed"},
		{"clock_failure", "clock_unavailable"},
		{"exchange_processing", "exchange_processing"},
		{"lane_refusal", "lane_refused"},
		{"issuance_processing", "issuance_processing"},
		{"request_termination", "request_termination"},
	}
	if !reflect.DeepEqual(golden.ErrorCleanupAttempts, wantAttempts) {
		t.Fatalf("error cleanup attempts = %+v, want %+v", golden.ErrorCleanupAttempts, wantAttempts)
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
		{"success", "terminal_committed", "one_cleanup_event", "may_be_open_or_already_fenced", "removed"},
		{"no_op", "unchanged", "no_event", "may_be_open_or_already_fenced", "unchanged"},
		{"cleanup_failure", "unchanged_or_uncertain", "staged_denial_preserved_only_if_visitor_ran", "fenced_until_reconciliation", "discarded"},
	}
	if !reflect.DeepEqual(golden.Outcomes, want) {
		t.Fatalf("cleanup outcomes = %+v, want %+v", golden.Outcomes, want)
	}
}
