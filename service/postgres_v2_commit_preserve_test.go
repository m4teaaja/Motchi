package service

import (
	"context"
	"errors"
	"runtime"
	"strings"
	"testing"
	"time"
)

// commitLockWaitDeadline bounds how long a test waits for Commit to block on
// the repository lock after it has passed its lock-free admission check.
const commitLockWaitDeadline = 5 * time.Second

func testCommitDenial(action, outcome string) DiscordAudit {
	return DiscordAudit{
		At:        time.Now().UTC().Truncate(time.Microsecond),
		RequestID: strings.Repeat("e", 32),
		Actor:     strings.Repeat("c", 32),
		Subject:   strings.Repeat("d", 32),
		Action:    action,
		Outcome:   outcome,
		Reason:    "must_preserve",
		Decision:  strings.Repeat("f", 32),
	}
}

// currentGoroutineID returns the runtime ID of the calling goroutine, read from
// the header line of its own stack ("goroutine N [state]:").
func currentGoroutineID() string {
	buf := make([]byte, 64)
	fields := strings.Fields(string(buf[:runtime.Stack(buf, false)]))
	if len(fields) < 2 || fields[0] != "goroutine" {
		return ""
	}
	return fields[1]
}

// waitForWorkerBlockedOnLock reports whether the goroutine with the given ID is
// parked in PostgresV2Store.Commit on the repository lock. Only that goroutine's
// stack block is considered, so another goroutine in Commit or another lock
// waiter cannot satisfy the wait. Such a call has already passed its lock-free
// AdmissionClosed check, so admission closed afterwards is observed only under
// the lock.
func waitForWorkerBlockedOnLock(workerID string) bool {
	if workerID == "" {
		return false
	}
	deadline := time.Now().Add(commitLockWaitDeadline)
	for time.Now().Before(deadline) {
		buf := make([]byte, 1<<20)
		dump := string(buf[:runtime.Stack(buf, true)])
		for _, block := range strings.Split(dump, "\n\n") {
			header, _, _ := strings.Cut(block, "\n")
			if !strings.HasPrefix(header, "goroutine "+workerID+" ") {
				continue
			}
			if strings.Contains(block, "(*PostgresV2Store).Commit(") && strings.Contains(block, "sync.(*RWMutex).Lock(") {
				return true
			}
		}
		time.Sleep(time.Millisecond)
	}
	return false
}

// commitClosedUnderLock drives Commit into its under-lock AdmissionClosed
// branch. The test holds the repository lock until Commit is parked on it, then
// fences admission and releases the lock.
func commitClosedUnderLock(t *testing.T, records []DiscordAudit) (*MemoryDenialJournal, int, error) {
	t.Helper()
	journal := NewMemoryDenialJournal(8)
	store := &PostgresV2Store{journal: journal}
	store.ready.Store(true)
	store.mu.Lock()
	releases, journaledAtRelease := 0, 0
	done := make(chan error, 1)
	workerID := make(chan string, 1)
	go func() {
		workerID <- currentGoroutineID()
		done <- store.Commit(context.Background(), records, func() { t.Error("apply ran after admission closed") }, func() {
			releases++
			entries, err := journal.Entries()
			if err != nil {
				t.Errorf("read journal at release: %v", err)
			}
			journaledAtRelease = len(entries)
		})
	}()
	if !waitForWorkerBlockedOnLock(<-workerID) {
		store.mu.Unlock()
		t.Fatal("Commit did not reach the repository lock")
	}
	store.failClosed()
	store.mu.Unlock()
	err := <-done
	// Denials must already be journaled when serialization is released.
	denials := 0
	for _, record := range records {
		if record.Outcome == "deny" {
			denials++
		}
	}
	if journaledAtRelease != denials {
		t.Errorf("journal held %d entries at release, want %d", journaledAtRelease, denials)
	}
	return journal, releases, err
}

// A denial staged by Commit must reach the denial journal when admission is
// closed under the repository lock, and it must be journaled before release.
func TestPostgresV2CommitClosedUnderLockPreservesStagedDenial(t *testing.T) {
	denial := testCommitDenial("qa.commit_closed_under_lock", "deny")
	journal, releases, err := commitClosedUnderLock(t, []DiscordAudit{denial})
	if !errors.Is(err, ErrUnavailable) {
		t.Fatalf("Commit err=%v, want ErrUnavailable", err)
	}
	if releases != 1 {
		t.Fatalf("releaseSerialization ran %d times, want 1", releases)
	}
	entries, err := journal.Entries()
	if err != nil || len(entries) != 1 {
		t.Fatalf("denial journal holds %d entries (err=%v), want exactly the staged denial: %+v", len(entries), err, entries)
	}
	if entries[0].ID == 0 || entries[0].Action != denial.Action || entries[0].Outcome != "deny" {
		t.Fatalf("journaled denial=%+v, want action %q with a nonzero event ID", entries[0], denial.Action)
	}
}

// Allow-only batches are intentionally not journaled during a primary outage:
// preserveDenialsLocked skips every non-deny outcome (service/postgres_v2.go).
func TestPostgresV2CommitClosedUnderLockDoesNotJournalAllowOnly(t *testing.T) {
	allow := testCommitDenial("qa.commit_allow_only", "allow")
	journal, releases, err := commitClosedUnderLock(t, []DiscordAudit{allow})
	if !errors.Is(err, ErrUnavailable) {
		t.Fatalf("Commit err=%v, want ErrUnavailable", err)
	}
	if releases != 1 {
		t.Fatalf("releaseSerialization ran %d times, want 1", releases)
	}
	if entries, err := journal.Entries(); err != nil || len(entries) != 0 {
		t.Fatalf("allow-only batch journaled %d entries (err=%v), want none", len(entries), err)
	}
}
