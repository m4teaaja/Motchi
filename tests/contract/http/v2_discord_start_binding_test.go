package http_test

import (
	"reflect"
	"testing"
)

type discordStartBindingGolden struct {
	Version             int
	AllowEvent          discordStartAuditTuple
	ReplayDenial        discordStartAuditTuple
	AcceptedTimeAdvance bool
	Outcomes            []struct {
		Name     string
		Status   int
		Binding  string
		Audit    string
		Headers  []string
		Rollback string
	}
}

type discordStartAuditTuple struct {
	Action, Outcome, Reason string
}

func TestV2DiscordStartBindingGolden(t *testing.T) {
	var golden discordStartBindingGolden
	v2Fixtures(t, "discord-start-binding-v1", &golden)
	if golden.Version != 1 || golden.AcceptedTimeAdvance {
		t.Fatal("browser start binding must be version 1 and must not advance accepted time")
	}
	if golden.AllowEvent != (discordStartAuditTuple{"discord.start", "allow", "bound"}) {
		t.Fatalf("allow tuple = %+v", golden.AllowEvent)
	}
	if golden.ReplayDenial != (discordStartAuditTuple{"discord.start", "deny", "spent_or_expired"}) {
		t.Fatalf("replay denial = %+v", golden.ReplayDenial)
	}
	want := []struct {
		name, binding, audit, rollback string
		status                         int
		headers                        []string
	}{
		{"success", "committed", "allow_event_committed", "not_applicable", 303, []string{"Location", "Set-Cookie"}},
		{"replay_denial", "unchanged", "replay_denial_staged", "not_applicable", 401, []string{}},
		{"definite_pre_commit_audit_failure", "not_committed", "not_committed", "proven", 503, []string{}},
		{"uncertain_post_commit_failure", "may_be_committed", "may_be_durable", "not_attested", 503, []string{}},
		{"under_one_second_live_noop", "unchanged", "no_allow_event_staged", "not_applicable", 401, []string{}},
	}
	if len(golden.Outcomes) != len(want) {
		t.Fatalf("outcome count = %d, want %d", len(golden.Outcomes), len(want))
	}
	for i, expected := range want {
		got := golden.Outcomes[i]
		if got.Name != expected.name || got.Status != expected.status || got.Binding != expected.binding ||
			got.Audit != expected.audit || got.Rollback != expected.rollback || !reflect.DeepEqual(got.Headers, expected.headers) {
			t.Errorf("outcome[%d] = %+v, want %+v", i, got, expected)
		}
	}
}
