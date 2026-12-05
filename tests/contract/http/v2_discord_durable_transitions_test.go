package http_test

import (
	"reflect"
	"testing"
)

func TestV2DiscordDurableTransitionsGolden(t *testing.T) {
	var golden struct {
		Version                                      int
		Status, Implementation, RequestID, EventTime string
		Identities                                   struct{ C, D, A, Columns string }
		AcceptedTimePrecision                        string
		Transitions                                  []struct {
			Request                                              string
			Event                                                []string
			Actor, Subject, From, To, AcceptedTime, CommitBefore string
			Response                                             struct {
				Status           int
				Code, RetryAfter string
			}
		}
		NonRows, ExistingCategories []string
		FailureRules                struct {
			ProvenPreCommit, RefreshPreCommit, RecoveredOutageDenial, OutageSample, OutageExclusions, Downstream, UncertainCommitOrCheckpoint, ProviderUnavailableResponse, RefreshUncertainChallengeSpend, ProviderOutagePersistenceFailure string
			RefreshProvenUncommitted                                                                                                                                                                                                         struct {
				Status           int
				Code, RetryAfter string
			}
			RefreshOutcomeUnknown struct {
				Status     int
				Code       string
				RetryAfter *string
			}
		}
	}
	v2Fixtures(t, "discord-durable-transitions-v1", &golden)
	if golden.Version != 1 || golden.Status != "steward_amendment_draft_pending_provider_and_consumer_review" || golden.Implementation != "none" {
		t.Fatalf("draft status = version %d, %q, implementation %q", golden.Version, golden.Status, golden.Implementation)
	}
	if golden.RequestID != "server_generated_id_of_transition_request_even_in_detached_bounded_context" || golden.EventTime != "qualified_utc_lower_bound_sampled_for_transition" {
		t.Fatalf("request/time definitions = %q / %q", golden.RequestID, golden.EventTime)
	}
	wantIDs := struct{ C, D, A, Columns string }{
		"lowercase_hex_first_16_bytes_sha256_of_stored_challenge_id_text",
		"lowercase_hex_first_16_bytes_hmac_sha256_keyed_by_flow_epoch_over_discord_colon_verified_discord_id",
		"existing_v2_account_pseudonym_lowercase_hex_first_16_bytes_hmac_sha256_keyed_by_v2_binding_key_over_v2_account_colon_verified_discord_id",
		"actor_then_subject",
	}
	if golden.Identities != wantIDs || golden.AcceptedTimePrecision != "postgres_storage_microsecond" {
		t.Fatalf("identity/time precision = %+v / %q", golden.Identities, golden.AcceptedTimePrecision)
	}
	want := []struct {
		request, action, outcome, reason, actor, subject, from, to, accepted, before string
		responseStatus                                                               int
		responseCode, retry                                                          string
	}{
		{"discord.confirm.local_code", "discord.confirm", "allow", "confirmed", "C", "C", "Staged", "Available", "unchanged", "none", 0, "", ""},
		{"discord.confirm.decision", "discord.confirm", "allow", "approved", "D", "C", "AwaitingApproval", "Approved", "unchanged", "none", 0, "", ""},
		{"discord.poll.first_winner", "discord.poll", "allow", "claimed", "C", "C", "Available", "Exchanging", "unchanged", "provider_work", 0, "", ""},
		{"discord.poll.verified_identity", "discord.provider", "allow", "identity_verified", "D", "C", "Exchanging", "AwaitingApproval", "unchanged", "none", 202, "", "10"},
		{"discord.poll.post_approval_winner", "discord.poll", "allow", "issuing", "D", "C", "Approved", "Issuing", "unchanged", "membership_work", 0, "", ""},
		{"discord.poll.provider_outage_redemption_or_identity", "discord.provider", "deny", "provider_unavailable", "C", "C", "Exchanging", "Terminal", "unchanged", "503_response", 503, "not_ready", "10"},
		{"discord.poll.provider_outage_membership", "discord.provider", "deny", "provider_unavailable", "D", "C", "Issuing", "Terminal", "unchanged", "503_response", 503, "not_ready", "10"},
		{"refresh.claim", "refresh.claim", "allow", "spent", "A", "A", "live", "Terminal", "validate_floor_advance_if_strictly_newer_at_storage_precision_equality_valid", "membership_work", 0, "", ""},
	}
	if len(golden.Transitions) != len(want) {
		t.Fatalf("transition count = %d, want %d", len(golden.Transitions), len(want))
	}
	for i, w := range want {
		g := golden.Transitions[i]
		if g.Request != w.request || !reflect.DeepEqual(g.Event, []string{w.action, w.outcome, w.reason}) || g.Actor != w.actor || g.Subject != w.subject || g.From != w.from || g.To != w.to || g.AcceptedTime != w.accepted || g.CommitBefore != w.before || g.Response.Status != w.responseStatus || g.Response.Code != w.responseCode || g.Response.RetryAfter != w.retry {
			t.Errorf("transition[%d] = %+v, want %+v", i, g, w)
		}
	}
	if !reflect.DeepEqual(golden.NonRows, []string{"waiting_poll_bounded_telemetry", "quota_rejection_bounded_telemetry"}) || !reflect.DeepEqual(golden.ExistingCategories, []string{"local_error", "cancellation", "definitive_provider_denial", "claim_expiry"}) {
		t.Fatalf("non-rows/categories = %v / %v", golden.NonRows, golden.ExistingCategories)
	}
	wantFailure := "interactive_discord_rows_only_rollback_phase_and_audit_together_return_503_not_ready_no_success_html_cookie_clearing_pending_acknowledgment_or_credentials"
	if golden.FailureRules.ProvenPreCommit != wantFailure || golden.FailureRules.Downstream != "only_after_repository_success" || golden.FailureRules.UncertainCommitOrCheckpoint != "keep_admission_fenced_never_claim_rollback" || golden.FailureRules.ProviderUnavailableResponse != "only_after_terminal_transition_and_audit_commit_and_protected_checkpoint" || golden.FailureRules.RefreshUncertainChallengeSpend != "allowed_if_service_proves_rotation_retirement_never_began" {
		t.Fatalf("failure rules = %+v", golden.FailureRules)
	}
	if golden.FailureRules.RefreshProvenUncommitted != (struct {
		Status           int
		Code, RetryAfter string
	}{503, "refresh_not_committed", "1"}) || golden.FailureRules.RefreshOutcomeUnknown.Status != 500 || golden.FailureRules.RefreshOutcomeUnknown.Code != "refresh_outcome_unknown" || golden.FailureRules.RefreshOutcomeUnknown.RetryAfter != nil {
		t.Fatalf("refresh failure policy = %+v", golden.FailureRules)
	}
	rules := golden.FailureRules
	if rules.RefreshPreCommit != "challenge_spend_failure_proven_or_uncertain_returns_503_refresh_not_committed_never_generic_not_ready_or_refresh_outcome_unknown" ||
		rules.ProviderOutagePersistenceFailure != "generic_503_not_ready_without_10_second_hint_proven_rollback_keeps_phase_uncertain_stays_fenced" ||
		rules.RecoveredOutageDenial != "proves_attempt_only" ||
		rules.OutageSample != "one_qualified_sample_under_serialization_for_liveness_and_event_time" ||
		rules.OutageExclusions != "cancellation_local_failure_definitive_denial_malformed_refused_redirect_clock_failure_and_expiry_keep_existing_paths" {
		t.Fatalf("refresh and outage rules = %+v", rules)
	}
}
