package service

import (
	"context"
	"encoding/base64"
	"testing"
	"time"
)

type cleanupTestStore struct {
	V2Repository
	claim  *DiscordClaim
	audits []DiscordAudit
}

type cleanupFailStore struct {
	*cleanupTestStore
	cachedCode string
}

func (s *cleanupFailStore) UpdateDiscord(context.Context, DiscordSelector, func(*DiscordClaim, DiscordTransaction) error) error {
	return ErrUnavailable
}

func (s *cleanupFailStore) discardDiscordCode(string) { s.cachedCode = "" }

type cleanupJournalStore struct {
	V2Repository
	claim   DiscordClaim
	cached  map[string]string
	journal []DiscordAudit
}

type cleanupJournalTx struct {
	DiscordTransaction
	staged *[]DiscordAudit
}

func (tx cleanupJournalTx) Audit(event DiscordAudit) error {
	*tx.staged = append(*tx.staged, event)
	return ErrUnavailable
}

func (s *cleanupJournalStore) UpdateDiscord(_ context.Context, _ DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	claim := s.claim
	var staged []DiscordAudit
	err := visit(&claim, cleanupJournalTx{staged: &staged})
	if err != nil {
		s.journal = append(s.journal, staged...)
		return err
	}
	s.claim = claim
	return nil
}

func (s *cleanupJournalStore) discardDiscordCode(id string) { delete(s.cached, id) }

type cleanupTestTx struct {
	DiscordTransaction
	audits *[]DiscordAudit
}

func (tx cleanupTestTx) Audit(event DiscordAudit) error {
	*tx.audits = append(*tx.audits, event)
	return nil
}

func (s *cleanupTestStore) UpdateDiscord(_ context.Context, _ DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	var claim *DiscordClaim
	if s.claim != nil {
		copy := *s.claim
		claim = &copy
	}
	tx := cleanupTestTx{audits: &s.audits}
	if err := visit(claim, tx); err != nil {
		return err
	}
	if claim != nil {
		s.claim = claim
	}
	return nil
}

func (s *cleanupTestStore) CreateDiscord(_ context.Context, claim DiscordClaim, _ time.Time, _ time.Duration) error {
	s.claim = &claim
	return nil
}

func TestDiscordCleanupEmitsEveryRuntimeReason(t *testing.T) {
	// This verifies cleanup's tuple formatting for caller-supplied reasons. It
	// does not prove that any production call site supplies those reasons.
	reasons := []string{
		"expired", "flow_closed", "clock_unavailable", "exchange_processing",
		"lane_refused", "issuance_processing", "request_termination",
	}
	for _, reason := range reasons {
		t.Run(reason, func(t *testing.T) {
			now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
			store := &cleanupTestStore{claim: &DiscordClaim{
				Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)},
				Epoch:     "epoch", Phase: DiscordStaged, Code: "disposable-code",
			}}
			flow := &DiscordV2{store: store, epoch: "epoch", fences: make(map[string]struct{}),
				qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
			ctx := context.WithValue(context.Background(), requestIDKey{}, "0123456789abcdef0123456789abcdef")
			flow.cleanup(ctx, "claim", reason)
			if store.claim.Phase != DiscordTerminal || store.claim.Code != "" {
				t.Fatal("cleanup did not terminalize the claim and clear its code")
			}
			if len(store.audits) != 1 {
				t.Fatalf("cleanup emitted %d audit events, want one", len(store.audits))
			}
			event := store.audits[0]
			if event.Action != "discord.cleanup" || event.Outcome != "deny" || event.Reason != reason || event.RequestID != "0123456789abcdef0123456789abcdef" {
				t.Fatalf("cleanup tuple/request ID = %+v", event)
			}
		})
	}
}

func TestDiscordCleanupTimerObservesNoOpAttempts(t *testing.T) {
	for _, tc := range []struct {
		name  string
		claim *DiscordClaim
	}{
		{name: "missing"},
		{name: "foreign epoch", claim: &DiscordClaim{Challenge: Challenge{ID: "claim"}, Epoch: "other", Phase: DiscordStaged}},
		{name: "terminal", claim: &DiscordClaim{Challenge: Challenge{ID: "claim"}, Epoch: "epoch", Phase: DiscordTerminal}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			store := &cleanupTestStore{claim: tc.claim}
			flow := &DiscordV2{store: store, epoch: "epoch", fences: make(map[string]struct{}),
				qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) {
					now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
					return now, now, 0, true
				}}
			attempt := make(chan string, 1)
			flow.cleanupAttempt = func(id, reason string) { attempt <- id + ":" + reason }
			time.AfterFunc(0, func() { flow.cleanup(context.Background(), "claim", "expired") })
			select {
			case got := <-attempt:
				if got != "claim:expired" {
					t.Fatalf("timer attempt = %q", got)
				}
			case <-time.After(time.Second):
				t.Fatal("timer did not visit cleanup")
			}
			if len(store.audits) != 0 {
				t.Fatal("no-op cleanup emitted an audit")
			}
		})
	}
}

func TestDiscordChallengeAfterFuncEmitsRuntimeCleanupReason(t *testing.T) {
	for _, reason := range []string{"expired", "flow_closed", "clock_unavailable"} {
		t.Run(reason, func(t *testing.T) {
			now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
			var samples int
			clock := func() (time.Time, time.Time, time.Duration, bool) {
				samples++
				switch samples {
				case 1:
					return now, now, 0, true
				case 2:
					return now, now, claimLifetime - 5*time.Millisecond, true
				case 3:
					if reason == "clock_unavailable" {
						return time.Time{}, time.Time{}, 0, false
					}
					return now, now, claimLifetime, true
				default:
					return now, now, claimLifetime, true
				}
			}
			store := &cleanupTestStore{claim: nil}
			flow := &DiscordV2{store: store, provider: discordProvider{config: validFlowConfig()}, epoch: "epoch",
				fences: make(map[string]struct{}), qualifiedTime: clock}
			completed := make(chan struct{})
			flow.cleanupAttempt = func(string, string) { close(completed) }
			key := base64.RawURLEncoding.EncodeToString(make([]byte, 32))
			challenge, err := flow.challenge(context.Background(), discordChallengeInput{Operation: "discord", Key: key,
				PKCE: strPtr(key), Start: strPtr(key), Confirm: strPtr(key)})
			if err != nil {
				t.Fatal(err)
			}
			if reason == "flow_closed" {
				flow.closed.Store(true)
			}
			select {
			case <-completed:
			case <-time.After(time.Second):
				t.Fatal("challenge AfterFunc did not complete cleanup")
			}
			if store.claim.ID != challenge.ID || len(store.audits) != 1 {
				t.Fatalf("timer claim/audits = %q/%d", store.claim.ID, len(store.audits))
			}
			e := store.audits[0]
			if e.Action != "discord.cleanup" || e.Outcome != "deny" || e.Reason != reason || e.RequestID != "" {
				t.Fatalf("timer cleanup tuple = %+v", e)
			}
		})
	}
}

func TestDiscordChallengeTimerRearmsWhenQualifiedCutoffTightens(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	var samples int
	clock := func() (time.Time, time.Time, time.Duration, bool) {
		samples++
		switch samples {
		case 1: // challenge creation
			return now, now, 0, true
		case 2: // initial timer is scheduled close to the UTC cutoff
			return now, now.Add(claimLifetime - 10*time.Millisecond), 0, true
		case 3: // the tightened UTC bound is still ahead; monotonic time is also live
			return now, now.Add(time.Second), claimLifetime - 5*time.Millisecond, true
		default: // the rearmed timer reaches the original monotonic deadline
			return now, now.Add(time.Second), claimLifetime, true
		}
	}
	store := &cleanupTestStore{}
	flow := &DiscordV2{store: store, provider: discordProvider{config: validFlowConfig()}, epoch: "epoch",
		fences: make(map[string]struct{}), qualifiedTime: clock}
	completed := make(chan string, 1)
	flow.cleanupAttempt = func(_ string, reason string) { completed <- reason }
	key := base64.RawURLEncoding.EncodeToString(make([]byte, 32))
	_, err := flow.challenge(context.Background(), discordChallengeInput{Operation: "discord", Key: key,
		PKCE: strPtr(key), Start: strPtr(key), Confirm: strPtr(key)})
	if err != nil {
		t.Fatal(err)
	}
	select {
	case reason := <-completed:
		if reason != "expired" {
			t.Fatalf("timer cleanup reason = %q, want expired", reason)
		}
	case <-time.After(time.Second):
		t.Fatal("rearmed challenge timer did not complete cleanup")
	}
	if len(store.audits) != 1 || store.audits[0].Reason != "expired" {
		t.Fatalf("cleanup audits = %+v, want one expired event", store.audits)
	}
}

func strPtr(value string) *string { return &value }

func TestDiscordLivenessCauseIsSpecific(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	claim := &DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Second)}, Epoch: "epoch", Phase: DiscordStaged, MonoUntil: time.Second}
	flow := &DiscordV2{epoch: "epoch", qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	if got := flow.livenessCause(claim); got != "" {
		t.Fatalf("live claim cause = %q", got)
	}
	flow.qualifiedTime = func() (time.Time, time.Time, time.Duration, bool) { return now, now, time.Second, true }
	if got := flow.livenessCause(claim); got != "expired" {
		t.Fatalf("expired claim cause = %q", got)
	}
	flow = &DiscordV2{epoch: "epoch", qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return time.Time{}, time.Time{}, 0, false }}
	if _, err := flow.timeSample(); err == nil {
		t.Fatal("invalid clock sample was accepted")
	}
	if got := flow.livenessCause(claim); got != "clock_unavailable" {
		t.Fatalf("failed clock cause = %q", got)
	}
	flow = &DiscordV2{epoch: "epoch"}
	flow.closed.Store(true)
	if got := flow.livenessCause(claim); got != "flow_closed" {
		t.Fatalf("closed flow cause = %q", got)
	}
}

func TestDiscordCleanupFailureBeforeVisitorDiscardsCodeWithoutJournal(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	store := &cleanupFailStore{cleanupTestStore: &cleanupTestStore{claim: &DiscordClaim{
		Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)}, Epoch: "epoch", Phase: DiscordStaged, Code: "durable-code",
	}}, cachedCode: "local-code"}
	flow := &DiscordV2{store: store, epoch: "epoch", qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	flow.cleanup(context.Background(), "claim", "request_termination")
	if !flow.closed.Load() || store.cachedCode != "" {
		t.Fatal("pre-visitor failure did not fence the flow and discard the local code")
	}
	if store.claim.Phase != DiscordStaged || store.claim.Code != "durable-code" || len(store.audits) != 0 {
		t.Fatal("pre-visitor failure changed durable credentials or created a journal audit")
	}
}

func TestDiscordCleanupAuditFailureDiscardsCachedCodeAndPreservesStagedDenial(t *testing.T) {
	now := time.Date(2026, 12, 5, 10, 0, 0, 0, time.UTC)
	store := &cleanupJournalStore{
		claim:  DiscordClaim{Challenge: Challenge{ID: "claim", ExpiresAt: now.Add(time.Minute)}, Epoch: "epoch", Phase: DiscordStaged, Code: "durable-code"},
		cached: map[string]string{"claim": "local-code"},
	}
	flow := &DiscordV2{store: newDurableV2Composition(store), epoch: "epoch",
		qualifiedTime: func() (time.Time, time.Time, time.Duration, bool) { return now, now, 0, true }}
	flow.cleanup(context.Background(), "claim", "expired")
	if !flow.closed.Load() || store.cached["claim"] != "" {
		t.Fatal("audit failure did not fence the flow and discard cached OAuth code")
	}
	if store.claim.Phase != DiscordStaged || store.claim.Code != "durable-code" {
		t.Fatal("failed transaction changed durable credentials")
	}
	if len(store.journal) != 1 || store.journal[0].Action != "discord.cleanup" || store.journal[0].Outcome != "deny" || store.journal[0].Reason != "expired" {
		t.Fatalf("recovered staged denial = %+v", store.journal)
	}
}
