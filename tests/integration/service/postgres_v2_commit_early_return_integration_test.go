package service_test

import (
	"context"
	"errors"
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestDurableV2CommitEarlyReturnPreservesDenialBeforeRelease covers the early
// return branches of PostgresV2Store.Commit that run before any primary
// transaction: a canceled context, and admission already closed before entry.
// The staged mandatory denial must reach the independent denial journal even
// when the serialization release callback panics, and the panic must reach the
// caller. No primary audit row may be written on these paths.
func TestDurableV2CommitEarlyReturnPreservesDenialBeforeRelease(t *testing.T) {
	for _, test := range []struct {
		name  string
		fence bool
	}{
		{name: "canceled context"},
		{name: "admission already closed", fence: true},
	} {
		t.Run(test.name, func(t *testing.T) {
			f := newV2GuardFixture(t)
			store := f.store
			if test.fence {
				// A commit with a canceled context and no staged records fences
				// admission without journaling anything, so the later commit takes
				// the AdmissionClosed entry branch with a fresh event ID.
				canceled, cancel := context.WithCancel(f.ctx)
				cancel()
				if err := store.Commit(canceled, nil, nil, nil); !errors.Is(err, svc.ErrUnavailable) {
					t.Fatalf("fencing Commit err=%v, want ErrUnavailable", err)
				}
				if store.Ready(f.ctx) {
					t.Fatal("fencing Commit left durable admission open")
				}
			}
			commitCtx := f.ctx
			if !test.fence {
				canceled, cancel := context.WithCancel(f.ctx)
				cancel()
				commitCtx = canceled
			}

			denial := denialAt("qa.commit_release_panic")
			const panicValue = "qa commit release panic"
			recovered := func() (value any) {
				defer func() { value = recover() }()
				_ = store.Commit(commitCtx, []svc.DiscordAudit{denial}, nil, func() { panic(panicValue) })
				return nil
			}()
			if recovered != panicValue {
				t.Fatalf("Commit release panic did not reach the caller: %v", recovered)
			}

			entries, err := f.journal.EntriesContext(f.ctx)
			if err != nil {
				t.Fatalf("read denial journal: %v", err)
			}
			var found []svc.AuditEvent
			for _, entry := range entries {
				if entry.Action == denial.Action {
					found = append(found, entry)
				}
			}
			if len(found) != 1 {
				t.Fatalf("denial journal holds %d copies of the staged denial, want exactly 1: entries=%+v", len(found), entries)
			}
			if found[0].ID == 0 {
				t.Fatal("journaled denial has event ID 0")
			}
			requireSameAudit(t, "journaled denial payload", found[0].DiscordAudit, denial)
			if store.Ready(f.ctx) {
				t.Fatal("early-return Commit left durable admission open")
			}
			if n := f.primaryAuditCount("early-return Commit", denial.Action); n != 0 {
				t.Fatalf("early-return Commit wrote %d primary audit rows, want 0", n)
			}
		})
	}
}
