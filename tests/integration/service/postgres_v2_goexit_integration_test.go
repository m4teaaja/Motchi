package service_test

import (
	"runtime"
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

// runGoexitCall runs call on its own goroutine and reports whether the goroutine
// returned normally from call. runtime.Goexit ends the goroutine without a
// return, so a false result proves the unwind did not finish normally. A panic
// would crash the test binary instead of being hidden here.
func runGoexitCall(t *testing.T, call func()) (returnedNormally bool) {
	t.Helper()
	done := make(chan struct{})
	go func() {
		defer close(done)
		call()
		returnedNormally = true
	}()
	// Always join: the call is bounded by the fixture context, and a stall is
	// reported by the test binary timeout instead of overlapping the teardown.
	<-done
	return returnedNormally
}

// requireGoexitPreserved checks the state a Goexit must leave behind: the staged
// denial is journaled once with its full payload, no primary row exists, and
// admission is fenced. A restart must then write that same event ID and payload
// into PostgreSQL.
func requireGoexitPreserved(t *testing.T, f *v2GuardFixture, label string, denial svc.DiscordAudit) {
	t.Helper()
	staged := f.stagedDenial(label, denial)
	if !f.store.AdmissionClosed() {
		t.Fatalf("%s: runtime.Goexit left the store admission open", label)
	}
	if f.store.Ready(f.ctx) {
		t.Fatalf("%s: runtime.Goexit left durable admission ready", label)
	}
	if n := f.primaryAuditCount(label, denial.Action); n != 0 {
		t.Fatalf("%s: runtime.Goexit committed its denial to primary audit before restart: count=%d", label, n)
	}
	if rows := f.primaryRows(label, denial.Action); len(rows) != 0 {
		t.Fatalf("%s: runtime.Goexit left primary rows before restart: %+v", label, rows)
	}
	f.restart(label)
	rows := f.primaryRows(label+" after restart", denial.Action)
	if len(rows) != 1 {
		t.Fatalf("%s: restart wrote %d primary rows for the denial, want exactly 1: %+v", label, len(rows), rows)
	}
	if rows[0].ID != staged.ID {
		t.Fatalf("%s: restarted primary row event ID=%d, want journaled ID %d", label, rows[0].ID, staged.ID)
	}
	requireSameAudit(t, label+": restarted primary row payload", rows[0].DiscordAudit, denial)
}

// TestDurableV2GoexitInCallerCodePreservesDenialAndFencesAdmission runs
// runtime.Goexit inside UpdateV2 and UpdateDiscord callbacks. The guard must
// preserve the staged denial, close admission and let the goroutine unwind
// without reaching the statement after the call.
func TestDurableV2GoexitInCallerCodePreservesDenialAndFencesAdmission(t *testing.T) {
	t.Run("UpdateV2 visitor", func(t *testing.T) {
		f := newV2GuardFixture(t)
		denial := denialAt("qa.v2_goexit_visitor")
		afterUpdate := false
		var auditErr error
		returned := runGoexitCall(t, func() {
			_ = f.store.UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
				if auditErr = tx.Audit(denial); auditErr != nil {
					return auditErr
				}
				runtime.Goexit()
				return nil
			})
			afterUpdate = true
		})
		if auditErr != nil {
			t.Fatalf("UpdateV2 visitor could not stage the denial: %v", auditErr)
		}
		if returned || afterUpdate {
			t.Fatalf("UpdateV2 visitor runtime.Goexit reached the statement after the call: returned=%v afterUpdate=%v", returned, afterUpdate)
		}
		requireGoexitPreserved(t, f, "UpdateV2 visitor runtime.Goexit", denial)
	})

	t.Run("UpdateV2 commit hook", func(t *testing.T) {
		f := newV2GuardFixture(t)
		denial := denialAt("qa.v2_goexit_hook")
		afterUpdate := false
		returned := runGoexitCall(t, func() {
			_ = f.store.UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
				tx.BeforeCommit(func() error {
					runtime.Goexit()
					return nil
				})
				return tx.Audit(denial)
			})
			afterUpdate = true
		})
		if returned || afterUpdate {
			t.Fatalf("UpdateV2 commit hook runtime.Goexit reached the statement after the call: returned=%v afterUpdate=%v", returned, afterUpdate)
		}
		requireGoexitPreserved(t, f, "UpdateV2 commit hook runtime.Goexit", denial)
	})

	t.Run("UpdateDiscord visitor", func(t *testing.T) {
		f := newV2GuardFixture(t)
		denial := denialAt("qa.discord_goexit_visitor")
		afterUpdate := false
		var auditErr error
		returned := runGoexitCall(t, func() {
			_ = f.store.UpdateDiscord(f.ctx, svc.DiscordSelector{ID: "qa-h6-goexit-miss"}, func(_ *svc.DiscordClaim, tx svc.DiscordTransaction) error {
				if auditErr = tx.Audit(denial); auditErr != nil {
					return auditErr
				}
				runtime.Goexit()
				return nil
			})
			afterUpdate = true
		})
		if auditErr != nil {
			t.Fatalf("UpdateDiscord visitor could not stage the denial: %v", auditErr)
		}
		if returned || afterUpdate {
			t.Fatalf("UpdateDiscord visitor runtime.Goexit reached the statement after the call: returned=%v afterUpdate=%v", returned, afterUpdate)
		}
		requireGoexitPreserved(t, f, "UpdateDiscord visitor runtime.Goexit", denial)
	})
}
