package service_test

import (
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

// Two separate preservation batches in one primary outage must each journal
// their own denial with a fresh event ID. Restart reconciliation must accept
// the journal and write each denial to the primary audit exactly once, in the
// order it was journaled.
func TestDurableV2SeparatePreservationBatchesInOneOutage(t *testing.T) {
	f := newV2GuardFixture(t)
	first := denialAt("qa.preserve_batch_first")
	second := denialAt("qa.preserve_batch_second")

	if err := f.store.PreserveDenialsContext(f.ctx, []svc.DiscordAudit{first}); err != nil {
		t.Fatalf("first preservation batch: %v", err)
	}
	if err := f.store.PreserveDenialsContext(f.ctx, []svc.DiscordAudit{second}); err != nil {
		t.Fatalf("second preservation batch in the same outage: %v", err)
	}
	entries, err := f.journal.EntriesContext(f.ctx)
	if err != nil || len(entries) != 2 {
		t.Fatalf("denial journal holds %d entries (err=%v), want 2: %+v", len(entries), err, entries)
	}
	requireSameAudit(t, "first journaled payload", entries[0].DiscordAudit, first)
	requireSameAudit(t, "second journaled payload", entries[1].DiscordAudit, second)
	if entries[0].ID == 0 || entries[1].ID <= entries[0].ID {
		t.Fatalf("journaled event IDs %d then %d are not strictly increasing", entries[0].ID, entries[1].ID)
	}

	// The identical denial preserved again must not add a journal entry.
	if err := f.store.PreserveDenialsContext(f.ctx, []svc.DiscordAudit{first}); err != nil {
		t.Fatalf("repeated identical preservation: %v", err)
	}
	again, err := f.journal.EntriesContext(f.ctx)
	if err != nil || len(again) != 2 || again[0] != entries[0] || again[1] != entries[1] {
		t.Fatalf("repeated identical preservation changed the journal (err=%v): before %+v after %+v", err, entries, again)
	}

	f.restart("restart after separate preservation batches")

	firstRows := f.primaryRows("first denial after restart", first.Action)
	secondRows := f.primaryRows("second denial after restart", second.Action)
	if len(firstRows) != 1 || len(secondRows) != 1 {
		t.Fatalf("primary audit holds %d and %d rows, want exactly one each", len(firstRows), len(secondRows))
	}
	requireSameAudit(t, "first primary payload", firstRows[0].DiscordAudit, first)
	requireSameAudit(t, "second primary payload", secondRows[0].DiscordAudit, second)
	if firstRows[0].ID != entries[0].ID || secondRows[0].ID != entries[1].ID {
		t.Fatalf("primary event IDs %d and %d, want journaled IDs %d and %d",
			firstRows[0].ID, secondRows[0].ID, entries[0].ID, entries[1].ID)
	}
	if firstRows[0].ID >= secondRows[0].ID {
		t.Fatalf("primary order %d then %d, want journal order", firstRows[0].ID, secondRows[0].ID)
	}
}
