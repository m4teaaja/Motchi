package service_test

import (
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestDurableV2HookPanicPreservesDenialAndFencesAdmission covers commit hooks
// registered through PostgresV2Store.UpdateV2. A panicking BeforeCommit hook
// must roll back, keep its staged denial in the denial journal, write no
// primary audit row, close admission, and let the panic value reach the caller.
// A restart must then reconcile the preserved denial into the primary audit.
// The journal entry and the restarted primary row must each carry the same
// event ID and the complete denial payload, not merely a matching count.
func TestDurableV2HookPanicPreservesDenialAndFencesAdmission(t *testing.T) {
	f := newV2GuardFixture(t)
	store := f.store

	// Positive control: an ordinary UpdateV2 with a passing hook commits its denial.
	controlDenial := denialAt("qa.v2_hook_control")
	hookRan := 0
	if err := store.UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
		tx.BeforeCommit(func() error { hookRan++; return nil })
		return tx.Audit(controlDenial)
	}); err != nil {
		t.Fatalf("positive control UpdateV2 failed: %v", err)
	}
	if hookRan != 1 {
		t.Fatalf("positive control commit hook ran %d times, want 1", hookRan)
	}
	if n := f.primaryAuditCount("positive control", controlDenial.Action); n != 1 {
		t.Fatalf("positive control committed %d denials, want 1", n)
	}
	controlRows := f.primaryRows("positive control", controlDenial.Action)
	if len(controlRows) != 1 {
		t.Fatalf("positive control stored %d primary rows, want exactly 1: %+v", len(controlRows), controlRows)
	}
	requireSameAudit(t, "positive control primary row payload", controlRows[0].DiscordAudit, controlDenial)
	if !store.Ready(f.ctx) {
		t.Fatal("positive control closed durable admission")
	}

	// A commit hook that panics must not lose the staged mandatory denial.
	panicDenial := denialAt("qa.v2_hook_panic")
	recovered := func() (value any) {
		defer func() { value = recover() }()
		_ = store.UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
			tx.BeforeCommit(func() error { panic("qa v2 hook panic") })
			return tx.Audit(panicDenial)
		})
		return nil
	}()
	if recovered != "qa v2 hook panic" {
		t.Fatalf("UpdateV2 hook panic did not reach the caller: %v", recovered)
	}
	staged := f.stagedDenial("UpdateV2 hook panic", panicDenial)
	if f.store.Ready(f.ctx) {
		t.Fatal("UpdateV2 hook panic left durable admission open")
	}
	if n := f.primaryAuditCount("UpdateV2 hook panic", panicDenial.Action); n != 0 {
		t.Fatalf("rolled-back UpdateV2 hook panic committed its denial to primary audit: count=%d", n)
	}
	if rows := f.primaryRows("UpdateV2 hook panic", panicDenial.Action); len(rows) != 0 {
		t.Fatalf("rolled-back UpdateV2 hook panic left primary rows: %+v", rows)
	}
	f.restart("UpdateV2 hook panic")
	if n := f.primaryAuditCount("UpdateV2 hook panic after restart", panicDenial.Action); n != 1 {
		t.Fatalf("restart did not reconcile the preserved denial into primary audit: count=%d", n)
	}
	rows := f.primaryRows("UpdateV2 hook panic after restart", panicDenial.Action)
	if len(rows) != 1 {
		t.Fatalf("restart wrote %d primary rows for the denial, want exactly 1: %+v", len(rows), rows)
	}
	if rows[0].ID != staged.ID {
		t.Fatalf("restarted primary row event ID=%d, want journaled ID %d", rows[0].ID, staged.ID)
	}
	requireSameAudit(t, "restarted primary row payload", rows[0].DiscordAudit, panicDenial)
}
