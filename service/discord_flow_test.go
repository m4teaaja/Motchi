package service

import (
	"errors"
	"testing"
	"time"
)

type durableFlowStore struct{ V2Repository }

func (durableFlowStore) durableV2Marker() {}

type forgedDurableFlowStore struct{ DurableV2Repository }

func validFlowConfig() Config {
	return Config{DiscordClientID: "1", DiscordClientSecret: "secret", DiscordBotToken: "bot",
		DiscordGuildID: "2", DiscordRoleCustomer: "3", DiscordRoleBetaTester: "4",
		DiscordRoleDeveloper: "5", DiscordRoleAdmin: "6", PublicURL: "https://motchi.example",
		DiscordRedirectURI: "https://motchi.example/v2/sessions/discord/callback",
		ProofIssuer:        "motchi", ProofAudience: "motchi-client"}
}

func TestNewDiscordV2RequiresQualifiedClock(t *testing.T) {
	store := newDurableV2Composition(durableFlowStore{})
	_, err := NewDiscordV2(validFlowConfig(), store, nil, nil, nil)
	if !errors.Is(err, ErrInvalid) {
		t.Fatalf("constructor accepted missing qualified clock: %v", err)
	}
	flow, err := NewDiscordV2(validFlowConfig(), store, nil, nil, func() (time.Time, time.Duration) {
		return time.Now().UTC(), 0
	})
	if err != nil || !flow.RepositoryAuthorized(false) {
		t.Fatalf("valid production composition rejected: flow=%v err=%v", flow != nil, err)
	}
}

func TestEmbeddedDurabilityMarkerIsNotProductionProvenance(t *testing.T) {
	_, err := NewDiscordV2(validFlowConfig(), forgedDurableFlowStore{}, nil, nil, func() (time.Time, time.Duration) {
		return time.Now().UTC(), 0
	})
	if !errors.Is(err, ErrUnavailable) {
		t.Fatalf("embedded exported marker authorized production V2: %v", err)
	}
}

func TestDiscordCleanupCodeCacheIsClearedOnCommitOrFailure(t *testing.T) {
	codes := map[string]string{"claim": "disposable-oauth-code"}
	commitDiscordCodeCache(codes, DiscordClaim{Challenge: Challenge{ID: "claim"}, Phase: DiscordTerminal})
	if _, ok := codes["claim"]; ok {
		t.Fatal("terminal cleanup commit retained the process-local OAuth code")
	}
	codes["claim"] = "disposable-oauth-code"
	store := &PostgresV2Store{codes: codes}
	store.discardDiscordCode("claim")
	if _, ok := codes["claim"]; ok {
		t.Fatal("failed cleanup left the process-local OAuth code reachable")
	}
}

func TestDiscordClaimChangeIncludesCodeOnlyMutation(t *testing.T) {
	before := DiscordClaim{Challenge: Challenge{ID: "claim"}, Phase: DiscordStaged, Code: "first"}
	after := before
	after.Code = "second"
	if !discordClaimChanged(before, after) {
		t.Fatal("OAuth code-only mutation was not recognized")
	}
	after.Code = before.Code
	if discordClaimChanged(before, after) {
		t.Fatal("unchanged claim was recognized as mutated")
	}
}
