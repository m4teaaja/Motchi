package http_test

import (
	"reflect"
	"testing"
)

type discordCallbackStagingGolden struct {
	Version             int
	AllowEvent          discordStartAuditTuple
	ReplayDenial        discordStartAuditTuple
	AcceptedTimeAdvance *bool
	Outcomes            []struct {
		Name, Phase, Audit, Rollback, Evidence, Precondition string
		Status                                               int
		Headers                                              []string
	}
}

func TestV2DiscordCallbackStagingGolden(t *testing.T) {
	var golden discordCallbackStagingGolden
	v2Fixtures(t, "discord-callback-staging-v1", &golden)
	if golden.Version != 1 || golden.AcceptedTimeAdvance == nil || *golden.AcceptedTimeAdvance {
		t.Fatal("Discord callback staging must be version 1 and must not advance accepted time")
	}
	if golden.AllowEvent != (discordStartAuditTuple{"discord.callback", "allow", "staged"}) {
		t.Fatalf("allow tuple = %+v", golden.AllowEvent)
	}
	if golden.ReplayDenial != (discordStartAuditTuple{"discord.callback", "deny", "replay_or_expired"}) {
		t.Fatalf("replay denial = %+v", golden.ReplayDenial)
	}
	want := []discordCallbackStagingGoldenOutcome{
		{name: "success", status: 303, phase: "committed", audit: "allow_event_committed", headers: []string{"Location"}, rollback: "not_applicable"},
		{name: "replay_denial", status: 303, phase: "unchanged", audit: "replay_denial_staged", headers: []string{"Location"}, rollback: "not_applicable"},
		{name: "clock_sample_failure", precondition: "matching_bound_code_callback", status: 303, phase: "terminal", audit: "replay_denial_staged", headers: []string{"Location"}, rollback: "not_applicable"},
		{name: "expired_boundary", status: 303, phase: "terminal", audit: "replay_denial_staged", headers: []string{"Location"}, rollback: "not_applicable"},
		{name: "audit_failure", status: 503, phase: "unchanged", audit: "not_committed", headers: []string{}, rollback: "proven"},
		{name: "uncertain_post_commit_failure", status: 503, phase: "may_be_committed", audit: "may_be_durable", headers: []string{}, rollback: "not_attested", evidence: "specification_only"},
	}
	if len(golden.Outcomes) != len(want) {
		t.Fatalf("outcome count = %d, want %d", len(golden.Outcomes), len(want))
	}
	for i, expected := range want {
		got := golden.Outcomes[i]
		if got.Name != expected.name || got.Status != expected.status || got.Phase != expected.phase || got.Audit != expected.audit || got.Evidence != expected.evidence || got.Precondition != expected.precondition ||
			got.Rollback != expected.rollback || !reflect.DeepEqual(got.Headers, expected.headers) {
			t.Fatalf("outcome %d = %+v, want %+v", i, got, expected)
		}
	}
}

type discordCallbackStagingGoldenOutcome struct {
	name, phase, audit, evidence, precondition string
	status                                     int
	headers                                    []string
	rollback                                   string
}
