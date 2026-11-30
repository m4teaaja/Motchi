package service_test

import (
	"bytes"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func newJournalFiles(t *testing.T) string {
	t.Helper()
	file := filepath.Join(t.TempDir(), "journal")
	if err := os.WriteFile(file, nil, 0600); err != nil {
		t.Fatal(err)
	}
	// The independently retained head record is pre-provisioned alongside the
	// journal frames (owned QA stand-in for an external checkpoint holder).
	if err := os.WriteFile(file+".head", nil, 0600); err != nil {
		t.Fatal(err)
	}
	return file
}

func TestDenialJournalSurvivesPrimaryAndProcessOutage(t *testing.T) {
	file := newJournalFiles(t)
	j, err := svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	audit := svc.NewMemoryAudit(16, j)
	primary := audit.Image()
	audit.SetUnavailable(true)
	event := svc.DiscordAudit{At: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC), Actor: strings.Repeat("a", 32),
		Subject: strings.Repeat("b", 32), RequestID: strings.Repeat("c", 32), Action: "refresh.proof", Outcome: "deny", Reason: "predecessor_replay"}
	if err := audit.Commit(t.Context(), []svc.DiscordAudit{event}, func() { t.Fatal("committed during outage") }); !errors.Is(err, svc.ErrUnavailable) {
		t.Fatal(err)
	}
	if err := j.Close(); err != nil {
		t.Fatal(err)
	}
	j, err = svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	defer j.Close()
	restored := svc.NewMemoryAudit(16, j)
	if err := restored.Restore(primary, primary.Checkpoint()); err != nil {
		t.Fatal(err)
	}
	image := restored.Image()
	if len(image.Records) != 1 || image.Records[0].DiscordAudit != event {
		t.Fatal("synced denial lost or changed on reopen")
	}
	if err := restored.Restore(image, image.Checkpoint()); err != nil {
		t.Fatal(err)
	}
	if err := restored.RetireJournal(image.Checkpoint()); err != nil {
		t.Fatal(err)
	}
	if entries, err := j.Entries(); err != nil || len(entries) != 0 || len(restored.Image().Records) != 1 {
		t.Fatal("retirement lost durable primary record or left journal entries")
	}
}

func TestDenialJournalRejectsDamagedFrames(t *testing.T) {
	for _, change := range []string{"torn", "hash", "nonregular"} {
		t.Run(change, func(t *testing.T) {
			dir := t.TempDir()
			file := filepath.Join(dir, "journal")
			if err := os.WriteFile(file, nil, 0600); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(file+".head", nil, 0600); err != nil {
				t.Fatal(err)
			}
			j, err := svc.OpenDenialJournal(file, 1)
			if err != nil {
				t.Fatal(err)
			}
			event := svc.AuditEvent{ID: 1, DiscordAudit: svc.DiscordAudit{At: time.Unix(20, 0).UTC(), Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}}
			if err = j.Append(event); err != nil {
				t.Fatal(err)
			}
			if err = j.Append(event); err != nil {
				t.Fatal("exact duplicate journal record failed", err)
			}
			other := event
			other.Reason = "changed"
			if err = j.Append(other); !errors.Is(err, svc.ErrUnavailable) {
				t.Fatal("conflicting ID was accepted")
			}
			if err = j.Close(); err != nil {
				t.Fatal(err)
			}
			raw, err := os.ReadFile(file)
			if err != nil {
				t.Fatal(err)
			}
			switch change {
			case "torn":
				raw = raw[:len(raw)-1]
			case "hash":
				raw = []byte(strings.Replace(string(raw), "bad_proof", "bad_proo1", 1))
			case "nonregular":
				// A nonregular object exercises the same pre-open rejection
				// without requiring Windows symlink privileges.
				file = dir
			}
			if change != "nonregular" {
				if err = os.WriteFile(file, raw, 0600); err != nil {
					t.Fatal(err)
				}
			}
			if j, err = svc.OpenDenialJournal(file, 1); !errors.Is(err, svc.ErrUnavailable) {
				if j != nil {
					_ = j.Close()
				}
				t.Fatalf("damaged or nonregular journal opened: %v", err)
			}
		})
	}
}

func TestDenialJournalRejectsTruncatedTailAndEmptyFile(t *testing.T) {
	at := func(unix int64) svc.DiscordAudit {
		return svc.DiscordAudit{At: time.Unix(unix, 0).UTC(), Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
	}
	for _, change := range []string{"tail", "empty"} {
		t.Run(change, func(t *testing.T) {
			file := newJournalFiles(t)
			j, err := svc.OpenDenialJournal(file, 4)
			if err != nil {
				t.Fatal(err)
			}
			if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: at(20)}); err != nil {
				t.Fatal(err)
			}
			if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: at(21)}); err != nil {
				t.Fatal(err)
			}
			if err = j.Close(); err != nil {
				t.Fatal(err)
			}
			switch change {
			case "tail":
				raw, err := os.ReadFile(file)
				if err != nil {
					t.Fatal(err)
				}
				if idx := bytes.IndexByte(raw, '\n'); idx >= 0 {
					// Drop every frame after the first; the retained head still
					// points at two frames.
					raw = raw[:idx+1]
				}
				if err = os.WriteFile(file, raw, 0600); err != nil {
					t.Fatal(err)
				}
			case "empty":
				if err = os.WriteFile(file, nil, 0600); err != nil {
					t.Fatal(err)
				}
			}
			if j, err = svc.OpenDenialJournal(file, 4); !errors.Is(err, svc.ErrUnavailable) {
				if j != nil {
					_ = j.Close()
				}
				t.Fatalf("%s journal reopened without its independently retained head: %v", change, err)
			}
		})
	}
}

func journalDenial(unix int64) svc.DiscordAudit {
	return svc.DiscordAudit{At: time.Unix(unix, 0).UTC(), Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
}

func TestDenialJournalRecoversAppendCrashBoundary(t *testing.T) {
	file := newJournalFiles(t)
	j, err := svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	headAfterFirst, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	// Simulate an interrupted append: the second frame is durable but its head
	// sync never completed. Restore the pre-append head and reopen.
	if err = os.WriteFile(file+".head", headAfterFirst, 0600); err != nil {
		t.Fatal(err)
	}
	j, err = svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatalf("interrupted append fenced restart: %v", err)
	}
	entries, err := j.Entries()
	if err != nil || len(entries) != 2 {
		t.Fatalf("recovered journal lost frames: %v, %d", err, len(entries))
	}
	// The head was re-synced forward, so a further append and reopen succeed.
	if err = j.Append(svc.AuditEvent{ID: 3, DiscordAudit: journalDenial(22)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	j, err = svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	defer j.Close()
	if entries, _ = j.Entries(); len(entries) != 3 {
		t.Fatalf("post-recovery append lost: %d entries", len(entries))
	}
}

func TestDenialJournalRecoversRetirementCrashBoundary(t *testing.T) {
	file := newJournalFiles(t)
	j, err := svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	e1 := svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}
	e2 := svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}
	if err = j.Append(e1); err != nil {
		t.Fatal(err)
	}
	if err = j.Append(e2); err != nil {
		t.Fatal(err)
	}
	journalBytes, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Retire([]svc.AuditEvent{e1, e2}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	// Simulate an interrupted retirement: the head advanced generations but the
	// journal truncate did not complete. Restore the stale frames and reopen.
	if err = os.WriteFile(file, journalBytes, 0600); err != nil {
		t.Fatal(err)
	}
	j, err = svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatalf("interrupted retirement fenced restart: %v", err)
	}
	defer j.Close()
	entries, err := j.Entries()
	if err != nil || len(entries) != 0 {
		t.Fatalf("stale retired frames were not discarded: %v, %d", err, len(entries))
	}
	if err = j.Append(svc.AuditEvent{ID: 3, DiscordAudit: journalDenial(22)}); err != nil {
		t.Fatalf("append after recovered retirement failed: %v", err)
	}
}

func TestDenialJournalRejectsSidecarCorruption(t *testing.T) {
	file := newJournalFiles(t)
	j, err := svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", []byte("not-json"), 0600); err != nil {
		t.Fatal(err)
	}
	if j, err = svc.OpenDenialJournal(file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("corrupted head sidecar reopened: %v", err)
	}
}

func TestDenialJournalRejectsHeadRollback(t *testing.T) {
	file := newJournalFiles(t)
	j, err := svc.OpenDenialJournal(file, 4)
	if err != nil {
		t.Fatal(err)
	}
	e1 := svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}
	if err = j.Append(e1); err != nil {
		t.Fatal(err)
	}
	headAfterFirst, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Retire([]svc.AuditEvent{e1}); err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	// Roll the retained monotonic checkpoint back to the first generation while
	// the journal still holds a newer-generation frame. The generation mismatch
	// must fence reopen. (A fully consistent rollback of both files is only
	// detectable by the externally protected checkpoint holder, not by the
	// same-directory QA stand-in.)
	if err = os.WriteFile(file+".head", headAfterFirst, 0600); err != nil {
		t.Fatal(err)
	}
	if j, err = svc.OpenDenialJournal(file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("rolled-back checkpoint reopened: %v", err)
	}
}
