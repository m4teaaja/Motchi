package service

import (
	"context"
	"errors"
	"strings"
	"testing"
	"time"
)

// preserveBatchStore is a ready repository whose protected checkpoint is at
// floor and whose denial journal is journal. No primary database is involved.
func preserveBatchStore(journal DenialJournal, floor uint64) *PostgresV2Store {
	store := &PostgresV2Store{journal: journal, codes: make(map[string]string)}
	store.protected.Audit.LastEventID = floor
	store.ready.Store(true)
	return store
}

func preserveBatchDenial(action string) DiscordAudit {
	return DiscordAudit{
		At:        time.Now().UTC().Truncate(time.Microsecond),
		RequestID: strings.Repeat("e", 32),
		Actor:     strings.Repeat("c", 32),
		Subject:   strings.Repeat("d", 32),
		Action:    action,
		Outcome:   "deny",
		Reason:    "must_preserve",
		Decision:  strings.Repeat("f", 32),
	}
}

func requireJournalEntries(t *testing.T, journal DenialJournal, want int) []AuditEvent {
	t.Helper()
	entries, err := journal.EntriesContext(context.Background())
	if err != nil {
		t.Fatalf("read journal: %v", err)
	}
	if len(entries) != want {
		t.Fatalf("journal holds %d entries, want %d: %+v", len(entries), want, entries)
	}
	return entries
}

// Two separate preservation batches during one outage must both reach the
// journal. The second batch cannot reuse the first batch's event ID.
func TestPreserveBatchesInOneOutageAllocateFreshIDs(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	first := preserveBatchDenial("qa.batch_first")
	second := preserveBatchDenial("qa.batch_second")

	if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{first}); err != nil {
		t.Fatalf("first batch: %v", err)
	}
	if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{second}); err != nil {
		t.Fatalf("second batch in the same outage: %v", err)
	}
	entries := requireJournalEntries(t, journal, 2)
	if entries[0].DiscordAudit != first || entries[1].DiscordAudit != second {
		t.Fatalf("journal order %+v, want first then second", entries)
	}
	if entries[0].ID <= 5 {
		t.Fatalf("first event ID %d is not above the protected checkpoint 5", entries[0].ID)
	}
	if entries[1].ID <= entries[0].ID {
		t.Fatalf("event IDs %d then %d are not strictly increasing", entries[0].ID, entries[1].ID)
	}
}

// IDs must also clear entries already in the journal, even when the protected
// checkpoint is far behind them.
func TestPreserveBatchAllocatesAboveJournaledEntries(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	if err := journal.Append(AuditEvent{ID: 20, DiscordAudit: preserveBatchDenial("qa.seeded")}); err != nil {
		t.Fatalf("seed journal: %v", err)
	}
	store := preserveBatchStore(journal, 5)
	if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{preserveBatchDenial("qa.after_seed")}); err != nil {
		t.Fatalf("preserve after seeded entry: %v", err)
	}
	entries := requireJournalEntries(t, journal, 2)
	if entries[1].ID <= 20 {
		t.Fatalf("new event ID %d does not clear the journaled ID 20", entries[1].ID)
	}
}

// Equal payloads in separate batches are separate events (a coarse clock and one
// request can produce them). The later one must not be absorbed by the earlier.
func TestPreserveIdenticalDenialInLaterBatchIsKept(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	denial := preserveBatchDenial("qa.repeat")
	for batch := 1; batch <= 2; batch++ {
		if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{denial}); err != nil {
			t.Fatalf("batch %d: %v", batch, err)
		}
	}
	entries := requireJournalEntries(t, journal, 2)
	if entries[0].ID != 6 || entries[1].ID != 7 || entries[0].DiscordAudit != denial || entries[1].DiscordAudit != denial {
		t.Fatalf("journal %+v, want the denial at 6 and 7", entries)
	}
}

// A failed journal read must not release the positions of the batch: the primary
// may already hold them.
type onceUnreadableJournal struct {
	*MemoryDenialJournal
	failed *bool
}

func (j onceUnreadableJournal) EntriesContext(ctx context.Context) ([]AuditEvent, error) {
	if !*j.failed {
		*j.failed = true
		return nil, ErrUnavailable
	}
	return j.MemoryDenialJournal.EntriesContext(ctx)
}

func TestPreserveUnreadableJournalStillReservesIDs(t *testing.T) {
	journal := onceUnreadableJournal{NewMemoryDenialJournal(8), new(bool)}
	store := preserveBatchStore(journal, 5)
	ctx := context.Background()
	allow := preserveBatchDenial("qa.committed_allow")
	allow.Outcome = "allow"
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{preserveBatchDenial("qa.committed_deny"), allow}); !errors.Is(err, ErrUnavailable) {
		t.Fatalf("unreadable journal err=%v, want ErrUnavailable", err)
	}
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{preserveBatchDenial("qa.after_recovery")}); err != nil {
		t.Fatalf("denial after journal recovery: %v", err)
	}
	// Floor 5: the failed batch may occupy 6 and 7.
	if entries := requireJournalEntries(t, journal.MemoryDenialJournal, 1); entries[0].ID != 8 {
		t.Fatalf("journal ID %d, want 8", entries[0].ID)
	}
}

// A batch that mixes allowed and denied outcomes journals only the denial, and
// the allowed record does not stop the denial from being journaled.
func TestPreserveMixedBatchJournalsOnlyDenials(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	allow := preserveBatchDenial("qa.allowed")
	allow.Outcome = "allow"
	allow.Reason = "ok"
	denial := preserveBatchDenial("qa.mixed_denial")
	if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{allow, denial}); err != nil {
		t.Fatalf("mixed batch: %v", err)
	}
	entries := requireJournalEntries(t, journal, 1)
	if entries[0].DiscordAudit != denial || entries[0].ID <= 5 {
		t.Fatalf("mixed batch journaled %+v, want the denial above checkpoint 5", entries[0])
	}
}

// Journal capacity failure must still fail closed and report unavailable.
func TestPreserveBatchCapacityFailureFailsClosed(t *testing.T) {
	journal := NewMemoryDenialJournal(1)
	store := preserveBatchStore(journal, 5)
	err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{preserveBatchDenial("qa.cap_one"), preserveBatchDenial("qa.cap_two")})
	if !errors.Is(err, ErrUnavailable) {
		t.Fatalf("over-capacity preservation err=%v, want ErrUnavailable", err)
	}
	if !store.AdmissionClosed() {
		t.Fatal("over-capacity preservation left admission open")
	}
	requireJournalEntries(t, journal, 1)
}

// A journal whose entries cannot be read must fail closed before any append.
type unreadableDenialJournal struct {
	*MemoryDenialJournal
}

func (j unreadableDenialJournal) EntriesContext(context.Context) ([]AuditEvent, error) {
	return nil, ErrUnavailable
}

func TestPreserveBatchUnreadableJournalFailsClosed(t *testing.T) {
	journal := unreadableDenialJournal{NewMemoryDenialJournal(8)}
	store := preserveBatchStore(journal, 5)
	err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{preserveBatchDenial("qa.unreadable")})
	if !errors.Is(err, ErrUnavailable) {
		t.Fatalf("unreadable journal err=%v, want ErrUnavailable", err)
	}
	if !store.AdmissionClosed() {
		t.Fatal("unreadable journal left admission open")
	}
	if entries, _ := journal.MemoryDenialJournal.Entries(); len(entries) != 0 {
		t.Fatalf("unreadable journal path appended %d entries", len(entries))
	}
}

// Commit's early-return path preserves denials with a canceled caller context.
// The denial must still be journaled: cancellation must not drop it.
func TestPreserveBatchCanceledCallerStillJournals(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	denial := preserveBatchDenial("qa.canceled_caller")
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{denial}); err != nil {
		t.Fatalf("preservation with canceled caller: %v", err)
	}
	entries := requireJournalEntries(t, journal, 1)
	if entries[0].DiscordAudit != denial || entries[0].ID <= 5 {
		t.Fatalf("canceled caller journaled %+v, want the denial above checkpoint 5", entries[0])
	}
}

// A failed batch may already have committed in primary, allowed records
// included. Every position it consumed stays reserved, so a later denial cannot
// collide with a primary row that was never journaled.
func TestPreserveBatchReservesIDsOfAllowedRecords(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	ctx := context.Background()
	observe := preserveBatchDenial("qa.observed")
	observe.Outcome = "observe"
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{preserveBatchDenial("qa.mixed_first"), observe}); err != nil {
		t.Fatalf("mixed batch: %v", err)
	}
	allow := preserveBatchDenial("qa.allow_only")
	allow.Outcome = "allow"
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{allow}); err != nil {
		t.Fatalf("allow-only batch: %v", err)
	}
	if err := store.PreserveDenialsContext(ctx, []DiscordAudit{preserveBatchDenial("qa.mixed_later")}); err != nil {
		t.Fatalf("later denial: %v", err)
	}
	entries := requireJournalEntries(t, journal, 2)
	// Floor 5: the first batch consumed 6 and 7, the allow-only batch 8.
	if entries[0].ID != 6 || entries[1].ID != 9 {
		t.Fatalf("journal IDs %d and %d, want 6 and 9", entries[0].ID, entries[1].ID)
	}
}

// Two staged denials with identical fields are two denials.
func TestPreserveIdenticalDenialsInOneBatchAreBothKept(t *testing.T) {
	journal := NewMemoryDenialJournal(8)
	store := preserveBatchStore(journal, 5)
	denial := preserveBatchDenial("qa.twins")
	if err := store.PreserveDenialsContext(context.Background(), []DiscordAudit{denial, denial}); err != nil {
		t.Fatalf("twin batch: %v", err)
	}
	entries := requireJournalEntries(t, journal, 2)
	if entries[0].ID != 6 || entries[1].ID != 7 {
		t.Fatalf("journal IDs %d and %d, want 6 and 7", entries[0].ID, entries[1].ID)
	}
}
