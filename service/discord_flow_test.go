package service

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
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

func TestProviderUnavailableRefusalUsesExactGenericRetryAfter(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	store := &cleanupJournalStore{claim: DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)}, Epoch: "epoch", MonoUntil: time.Minute, Phase: DiscordExchanging}}
	flow := &DiscordV2{store: newDurableV2Composition(store), epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	err := flow.providerUnavailable(context.Background(), "claim", DiscordExchanging)
	var api *APIError
	if !errors.As(err, &api) || api.Status != 503 || api.Code != "not_ready" || api.RetryAfter != 1 {
		t.Fatalf("uncommitted outage response = %#v, want generic 503 not_ready Retry-After 1 (err %v)", api, err)
	}
	rr := httptest.NewRecorder()
	discordError(rr, err)
	if rr.Code != http.StatusServiceUnavailable || rr.Header().Get("Retry-After") != "1" {
		t.Fatalf("generic outage wire response = %d Retry-After %q, want 503 and exact generic value 1", rr.Code, rr.Header().Get("Retry-After"))
	}
}

type outageWaitStore struct {
	*cleanupTestStore
	entered chan struct{}
	release chan struct{}
}

func (s *outageWaitStore) UpdateDiscord(ctx context.Context, selector DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	close(s.entered)
	<-s.release // Model a repository lock wait that does not observe request cancellation.
	return s.cleanupTestStore.UpdateDiscord(ctx, selector, visit)
}

func TestProviderUnavailableChecksCancellationInsideSerializedTransition(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	base := &cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)}, Epoch: "epoch", MonoUntil: time.Minute, Phase: DiscordExchanging}}
	store := &outageWaitStore{cleanupTestStore: base, entered: make(chan struct{}), release: make(chan struct{})}
	flow := &DiscordV2{store: store, epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- flow.providerUnavailable(ctx, "claim", DiscordExchanging) }()
	<-store.entered
	cancel()
	close(store.release)
	if err := <-done; !errors.Is(err, ErrUnauth) {
		t.Fatalf("canceled outage transition = %v, want cancellation denial", err)
	}
	if base.claim.Phase != DiscordExchanging || len(base.audits) != 0 {
		t.Fatalf("canceled transition changed claim/audit: phase=%v rows=%+v", base.claim.Phase, base.audits)
	}
}

func TestExpiredWorkCancellationUsesAuditedLivenessCleanup(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	store := &cleanupTestStore{claim: &DiscordClaim{
		Challenge: Challenge{ID: "claim", ExpiresAt: now}, Epoch: "epoch", Phase: DiscordExchanging,
		MonoUntil: time.Second, Code: "disposable-code",
	}}
	flow := &DiscordV2{store: store, epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, time.Second, true }}
	ctx, cancel := context.WithCancel(context.Background())
	cancel() // The original work context has already been canceled by its claim cutoff.
	work := *store.claim
	if err := flow.exchange(ctx, &work, "verifier"); !errors.Is(err, ErrUnauth) {
		t.Fatalf("expired exchange = %v, want authentication failure", err)
	}
	if store.claim.Phase != DiscordTerminal || len(store.audits) != 1 || store.audits[0].Action != "discord.cleanup" || store.audits[0].Reason != "expired" {
		t.Fatalf("expiry cleanup claim/audit = phase %v, rows %+v; want terminal and one audited expired cleanup", store.claim.Phase, store.audits)
	}
}

func TestLocalClaimFailureCarriesGenericRetryAfter(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	for name, cause := range map[string]error{"local": errors.New("local processing failure"), "canceled": context.Canceled} {
		store := &cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)}, Epoch: "epoch", MonoUntil: time.Minute, Phase: DiscordExchanging}}
		flow := &DiscordV2{store: store, epoch: "epoch",
			qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
		err := flow.claimFailure(context.Background(), "claim", cause)
		var api *APIError
		if !errors.As(err, &api) || api.Status != 503 || api.RetryAfter != 1 {
			t.Errorf("%s failure = %#v (%v), want generic 503 with Retry-After 1", name, api, err)
		}
	}
}

func TestProviderUnavailableOrdersExpiryBeforeCancellation(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	claim := func(expires time.Time) *cleanupTestStore {
		return &cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: expires}, Epoch: "epoch", MonoUntil: time.Minute, Phase: DiscordExchanging}}
	}
	// Cutoff already cancelled the work context: expiry still gets its audited path.
	store := claim(now)
	flow := &DiscordV2{store: store, epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := flow.providerUnavailable(ctx, "claim", DiscordExchanging); !errors.Is(err, ErrUnauth) {
		t.Fatalf("expired and canceled = %v, want authentication failure", err)
	}
	if len(store.audits) != 1 || store.audits[0].Action != "discord.cleanup" || store.audits[0].Reason != "expired" {
		t.Fatalf("expired and canceled rows = %+v, want one audited expired cleanup", store.audits)
	}
	// Cancellation arriving during the time sample must not commit an outage row.
	store = claim(now.Add(time.Minute))
	ctx, cancel = context.WithCancel(context.Background())
	defer cancel()
	flow = &DiscordV2{store: store, epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { cancel(); return now, now, 0, true }}
	if err := flow.providerUnavailable(ctx, "claim", DiscordExchanging); !errors.Is(err, ErrUnauth) {
		t.Fatalf("canceled during sample = %v, want authentication failure", err)
	}
	if len(store.audits) != 0 || store.claim.Phase != DiscordExchanging {
		t.Fatalf("canceled during sample changed claim: phase=%v rows=%+v", store.claim.Phase, store.audits)
	}
}

type failingCommitStore struct{ *cleanupTestStore }

// The visit runs and stages its rows, then the commit or checkpoint fails.
func (s failingCommitStore) UpdateDiscord(ctx context.Context, selector DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	if err := s.cleanupTestStore.UpdateDiscord(ctx, selector, visit); err != nil {
		return err
	}
	return errors.New("commit not acknowledged")
}

func TestProviderUnavailableUncommittedExpiryReturnsGeneric(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	store := failingCommitStore{&cleanupTestStore{claim: &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now}, Epoch: "epoch", MonoUntil: time.Minute, Phase: DiscordExchanging}}}
	flow := &DiscordV2{store: store, epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	err := flow.providerUnavailable(context.Background(), "claim", DiscordExchanging)
	var api *APIError
	if !errors.As(err, &api) || api.Status != 503 || api.RetryAfter != 1 || !errors.Is(err, errProviderUnavailableUncommitted) {
		t.Fatalf("uncommitted expiry = %v, want the generic uncommitted 503", err)
	}
}
