package service

import (
	"bytes"
	"context"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
	"time"
)

type journalRecoveryCheckpoint struct{ value JournalCheckpoint }

func (c *journalRecoveryCheckpoint) Load(ctx context.Context) (JournalCheckpoint, error) {
	if err := ctx.Err(); err != nil {
		return JournalCheckpoint{}, err
	}
	return c.value, nil
}

func (c *journalRecoveryCheckpoint) Advance(ctx context.Context, expected, next JournalCheckpoint) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	if c.value != expected {
		return ErrConflict
	}
	c.value = next
	return nil
}

type syncBeforeHeadFile struct {
	*os.File
	headPath string
	prior    []byte
	observed bool
}

func (f *syncBeforeHeadFile) Sync() error {
	head, err := os.ReadFile(f.headPath)
	if err != nil {
		return err
	}
	if !bytes.Equal(head, f.prior) {
		return ErrUnavailable
	}
	f.observed = true
	return f.File.Sync()
}

func TestDenialJournalRecoverySyncsFramesBeforeAdvancingHead(t *testing.T) {
	path := filepath.Join(t.TempDir(), "journal")
	if err := os.WriteFile(path, nil, 0600); err != nil {
		t.Fatal(err)
	}
	// Provision the canonical generation-zero head with the empty-chain digest.
	genesis, err := json.Marshal(journalHead{Digest: "0000000000000000000000000000000000000000000000000000000000000000"})
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path+denialJournalHeadSuffix, genesis, 0600); err != nil {
		t.Fatal(err)
	}
	checkpoint := &journalRecoveryCheckpoint{}
	journal, err := OpenDenialJournal(path, 8, checkpoint)
	if err != nil {
		t.Fatal(err)
	}
	event := func(id int64) AuditEvent {
		return AuditEvent{ID: uint64(id), DiscordAudit: DiscordAudit{At: time.Unix(id, 0).UTC(), Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}}
	}
	if err = journal.Append(event(1)); err != nil {
		t.Fatal(err)
	}
	priorHead, err := os.ReadFile(path + denialJournalHeadSuffix)
	if err != nil {
		t.Fatal(err)
	}
	if err = journal.Append(event(2)); err != nil {
		t.Fatal(err)
	}
	if err = journal.Close(); err != nil {
		t.Fatal(err)
	}
	// Model the crash boundary after the independent checkpoint advanced but
	// before the local head replacement. Recovery must sync the complete frame
	// file while this old head is still installed, then publish the new head.
	if err = os.WriteFile(path+denialJournalHeadSuffix, priorHead, 0600); err != nil {
		t.Fatal(err)
	}
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		t.Fatal(err)
	}
	observed := &syncBeforeHeadFile{File: f, headPath: path + denialJournalHeadSuffix, prior: priorHead}
	recovery := &FileDenialJournal{file: observed, headPath: path + denialJournalHeadSuffix,
		memory: NewMemoryDenialJournal(8), checkpoint: checkpoint, operations: newJournalGate(), replaceHead: replaceJournalHead}
	if !recovery.load() {
		_ = recovery.Close()
		t.Fatal("recovery rejected a durable journal with a lagging local head")
	}
	defer recovery.Close()
	if !observed.observed {
		t.Fatal("recovery advanced the head without syncing journal frames")
	}
	currentHead, err := os.ReadFile(path + denialJournalHeadSuffix)
	if err != nil {
		t.Fatal(err)
	}
	var head journalHead
	if err = json.Unmarshal(currentHead, &head); err != nil || head.Sequence != 2 || head.EventID != 2 || head.Digest != hex.EncodeToString(checkpoint.value.Head.Digest[:]) {
		t.Fatalf("recovery did not publish checkpoint head after sync: head=%+v err=%v", head, err)
	}
}
