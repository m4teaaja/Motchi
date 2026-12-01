package service

import (
	"context"
	"sync/atomic"
	"testing"
	"time"
)

type postFlushJournalRace struct {
	*MemoryDenialJournal
	block   atomic.Bool
	entered chan struct{}
	release chan struct{}
}

func (j *postFlushJournalRace) Append(e AuditEvent) error {
	if j.block.CompareAndSwap(true, false) {
		close(j.entered)
		<-j.release
	}
	return j.MemoryDenialJournal.Append(e)
}

func TestRestoreWaitsForWriterAcknowledgementAfterFlush(t *testing.T) {
	journal := &postFlushJournalRace{MemoryDenialJournal: NewMemoryDenialJournal(4), entered: make(chan struct{}), release: make(chan struct{})}
	audit := NewMemoryAudit(8, journal)
	initial := audit.Image()
	flushed, resume := make(chan struct{}), make(chan struct{})
	var pauseOnce atomic.Bool
	audit.afterRestoreFlush = func() {
		if pauseOnce.CompareAndSwap(false, true) {
			close(flushed)
			<-resume
		}
	}
	journal.block.Store(true)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	restored := make(chan error, 1)
	go func() { restored <- audit.RestoreContext(ctx, initial, initial.Checkpoint()) }()
	select {
	case <-flushed:
	case <-ctx.Done():
		t.Fatal("restore did not reach post-flush barrier")
	}
	denial := DiscordAudit{At: time.Unix(1_800_000_000, 0).UTC(), Actor: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", Subject: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
		RequestID: "cccccccccccccccccccccccccccccccc", Action: "refresh.proof", Outcome: "deny", Reason: "replay"}
	preserved := make(chan error, 1)
	go func() { preserved <- audit.PreserveDenialsContext(ctx, []DiscordAudit{denial}) }()
	select {
	case <-journal.entered:
	case <-ctx.Done():
		t.Fatal("writer did not dequeue post-flush denial")
	}
	close(resume)
	select {
	case err := <-restored:
		t.Fatalf("restore reopened before the dequeued denial was durable: %v", err)
	case <-time.After(50 * time.Millisecond):
	}
	close(journal.release)
	select {
	case err := <-preserved:
		if err != nil {
			t.Fatal(err)
		}
	case <-ctx.Done():
		t.Fatal("denial writer did not acknowledge")
	}
	select {
	case err := <-restored:
		if err != nil {
			t.Fatal(err)
		}
	case <-ctx.Done():
		t.Fatal("restore did not reconcile acknowledged denial")
	}
	image := audit.Image()
	if len(image.Records) != 1 || image.Records[0].DiscordAudit != denial {
		t.Fatal("restore reopened without the writer-acknowledged denial")
	}
}

func TestJournalReadAndRetireRespectContextWhileWaitingForOwner(t *testing.T) {
	journal := &FileDenialJournal{operations: make(chan struct{}, 1)}
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, err := journal.EntriesContext(ctx); err == nil {
		t.Fatal("journal read ignored cancellation while waiting for the operation owner")
	}
	if err := journal.RetireContext(ctx, nil); err == nil {
		t.Fatal("journal retirement ignored cancellation while waiting for the operation owner")
	}
}
