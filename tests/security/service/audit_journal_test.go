package service_test

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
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
	// Provision a canonical genesis anchor; empty journal/head pairs are not a
	// valid initialization signal and must never reopen admission.
	genesis, err := json.Marshal(struct {
		Generation uint64 `json:"g"`
		Sequence   uint64 `json:"s"`
		EventID    uint64 `json:"e"`
		Digest     string `json:"d"`
	}{0, 0, 0, strings.Repeat("0", 64)})
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(file+".head", genesis, 0600); err != nil {
		t.Fatal(err)
	}
	checkpointStores.Store(file, &testJournalCheckpoint{value: svc.JournalCheckpoint{Generation: 0}})
	return file
}

type testJournalCheckpoint struct {
	mu    sync.Mutex
	value svc.JournalCheckpoint
}

func lockJournalCheckpoint(ctx context.Context, mu *sync.Mutex) bool {
	for {
		if mu.TryLock() {
			if ctx.Err() != nil {
				mu.Unlock()
				return false
			}
			return true
		}
		if ctx.Err() != nil {
			return false
		}
		runtime.Gosched()
	}
}

func (c *testJournalCheckpoint) Load(ctx context.Context) (svc.JournalCheckpoint, error) {
	if !lockJournalCheckpoint(ctx, &c.mu) {
		return svc.JournalCheckpoint{}, ctx.Err()
	}
	defer c.mu.Unlock()
	return c.value, nil
}

func (c *testJournalCheckpoint) Advance(ctx context.Context, expected, next svc.JournalCheckpoint) error {
	if !lockJournalCheckpoint(ctx, &c.mu) {
		return ctx.Err()
	}
	defer c.mu.Unlock()
	if c.value != expected {
		return svc.ErrConflict
	}
	c.value = next
	return nil
}

var checkpointStores sync.Map

func openJournal(t *testing.T, path string, limit int) (*svc.FileDenialJournal, error) {
	t.Helper()
	value, ok := checkpointStores.Load(path)
	if !ok {
		return nil, svc.ErrUnavailable
	}
	return svc.OpenDenialJournal(path, limit, value.(svc.JournalCheckpointStore))
}

func journalCheckpoint(t *testing.T, path string) *testJournalCheckpoint {
	t.Helper()
	value, ok := checkpointStores.Load(path)
	if !ok {
		t.Fatal("fixture checkpoint not registered")
	}
	return value.(*testJournalCheckpoint)
}

func TestDenialJournalSurvivesPrimaryAndProcessOutage(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	audit := svc.NewMemoryAudit(16, j)
	primary := audit.Image()
	audit.SetUnavailable(true)
	event := svc.DiscordAudit{At: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC), Actor: strings.Repeat("a", 32),
		Subject: strings.Repeat("b", 32), RequestID: strings.Repeat("c", 32), Action: "refresh.proof", Outcome: "deny", Reason: "predecessor_replay"}
	if err := audit.Commit(t.Context(), []svc.DiscordAudit{event}, func() { t.Fatal("committed during outage") }, nil); !errors.Is(err, svc.ErrUnavailable) {
		t.Fatal(err)
	}
	// The denial is enqueued to the ordered writer; wait for it to reach the
	// journal before closing the store.
	audit.Flush()
	if err := j.Close(); err != nil {
		t.Fatal(err)
	}
	j, err = openJournal(t, file, 4)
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
			file := newJournalFiles(t)
			checkpoint := journalCheckpoint(t, file)
			j, err := openJournal(t, file, 1)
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
			var candidate *svc.FileDenialJournal
			if change == "nonregular" {
				// Exercise OpenDenialJournal itself. The directory is deliberately
				// not registered in the fixture lookup table used by openJournal.
				candidate, err = svc.OpenDenialJournal(dir, 1, checkpoint)
			} else {
				candidate, err = openJournal(t, file, 1)
			}
			if !errors.Is(err, svc.ErrUnavailable) {
				if candidate != nil {
					_ = candidate.Close()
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
			j, err := openJournal(t, file, 4)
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
			if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
				if j != nil {
					_ = j.Close()
				}
				t.Fatalf("%s journal reopened without its independently retained head: %v", change, err)
			}
		})
	}
}

func TestDenialJournalRejectsEmptyPairThroughJournalOpen(t *testing.T) {
	file := newJournalFiles(t)
	if err := os.WriteFile(file+".head", nil, 0600); err != nil {
		t.Fatal(err)
	}
	cp := journalCheckpoint(t, file)
	if journal, err := svc.OpenDenialJournal(file, 4, cp); !errors.Is(err, svc.ErrUnavailable) {
		if journal != nil {
			_ = journal.Close()
		}
		t.Fatalf("empty journal/head pair opened: %v", err)
	}
}

func journalDenial(unix int64) svc.DiscordAudit {
	return svc.DiscordAudit{At: time.Unix(unix, 0).UTC(), Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
}

func TestDenialJournalRecoversAppendCrashBoundary(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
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
	j, err = openJournal(t, file, 4)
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
	j, err = openJournal(t, file, 4)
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
	j, err := openJournal(t, file, 4)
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
	staleHead, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Retire([]svc.AuditEvent{e1, e2}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	// Simulate a crash after the external monotonic checkpoint advanced but
	// before local head replacement or journal truncation.
	if err = os.WriteFile(file, journalBytes, 0600); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", staleHead, 0600); err != nil {
		t.Fatal(err)
	}
	j, err = openJournal(t, file, 4)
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

func TestRetirementRecoveryVerifiesMixedLegacyAndCurrentFrames(t *testing.T) {
	for _, boundary := range []string{"old-sidecar", "new-sidecar"} {
		t.Run(boundary, func(t *testing.T) {
			file := newJournalFiles(t)
			first := svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}
			type legacyEvent struct {
				ID                        uint64
				At                        time.Time
				RequestID, Actor, Subject string
				Action, Outcome, Reason   string
				Release                   [3]svc.AuditRelease
				Decision                  string
			}
			type legacyRecord struct {
				legacyEvent
				Previous, Hash [32]byte
			}
			body, err := json.Marshal(legacyEvent{ID: first.ID, At: first.At, RequestID: first.RequestID,
				Actor: first.Actor, Subject: first.Subject, Action: first.Action, Outcome: first.Outcome,
				Reason: first.Reason, Release: first.Release, Decision: first.Decision})
			if err != nil {
				t.Fatal(err)
			}
			h := sha256.New()
			_, _ = h.Write([]byte("motchi.audit.v2\x00"))
			_, _ = h.Write(make([]byte, 32))
			_, _ = h.Write(body)
			var digest [32]byte
			copy(digest[:], h.Sum(nil))
			flat, err := json.Marshal(legacyRecord{legacyEvent: legacyEvent{ID: first.ID, At: first.At,
				RequestID: first.RequestID, Actor: first.Actor, Subject: first.Subject, Action: first.Action,
				Outcome: first.Outcome, Reason: first.Reason, Release: first.Release, Decision: first.Decision}, Hash: digest})
			if err != nil {
				t.Fatal(err)
			}
			if err = os.WriteFile(file, append(flat, '\n'), 0600); err != nil {
				t.Fatal(err)
			}
			anchor := svc.AuditAnchor{Sequence: 1, EventID: first.ID, Digest: digest}
			cp := journalCheckpoint(t, file)
			cp.mu.Lock()
			cp.value = svc.JournalCheckpoint{Generation: 0, Head: anchor}
			cp.mu.Unlock()
			head, err := json.Marshal(struct {
				Generation uint64 `json:"g"`
				Sequence   uint64 `json:"s"`
				EventID    uint64 `json:"e"`
				Digest     string `json:"d"`
			}{0, anchor.Sequence, anchor.EventID, hex.EncodeToString(anchor.Digest[:])})
			if err != nil {
				t.Fatal(err)
			}
			if err = os.WriteFile(file+".head", head, 0600); err != nil {
				t.Fatal(err)
			}
			j, err := openJournal(t, file, 4)
			if err != nil {
				t.Fatalf("legacy frame did not reopen: %v", err)
			}
			second := svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}
			if err = j.Append(second); err != nil {
				t.Fatal(err)
			}
			frames, err := os.ReadFile(file)
			if err != nil {
				t.Fatal(err)
			}
			oldHead, err := os.ReadFile(file + ".head")
			if err != nil {
				t.Fatal(err)
			}
			if err = j.Retire([]svc.AuditEvent{first, second}); err != nil {
				t.Fatal(err)
			}
			if err = j.Close(); err != nil {
				t.Fatal(err)
			}
			if boundary == "old-sidecar" {
				if err = os.WriteFile(file+".head", oldHead, 0600); err != nil {
					t.Fatal(err)
				}
			}
			if err = os.WriteFile(file, frames, 0600); err != nil {
				t.Fatal(err)
			}
			j, err = openJournal(t, file, 4)
			if err != nil {
				t.Fatalf("mixed-frame retirement recovery failed at %s: %v", boundary, err)
			}
			entries, err := j.Entries()
			if err != nil || len(entries) != 0 {
				t.Fatalf("retired mixed frames remained at %s: %v, %d", boundary, err, len(entries))
			}
			_ = j.Close()
		})
	}
}

func TestDenialJournalRecoversEmptyRetirementCrashBoundary(t *testing.T) {
	file := newJournalFiles(t)
	oldHead, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Retire(nil); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	// Crash after the external generation checkpoint advanced but before the
	// local generation head replacement. Empty retirement has no frames to
	// validate or discard, but it still must recover monotonically.
	if err = os.WriteFile(file+".head", oldHead, 0600); err != nil {
		t.Fatal(err)
	}
	j, err = openJournal(t, file, 4)
	if err != nil {
		t.Fatalf("empty retirement recovery fenced restart: %v", err)
	}
	defer j.Close()
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatalf("append after empty retirement recovery failed: %v", err)
	}
}

func TestDenialJournalRejectsStaleGenerationBeforeTruncatingCurrentFrame(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	retired := svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}
	if err = j.Append(retired); err != nil {
		t.Fatal(err)
	}
	staleFrame, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	staleHead, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Retire([]svc.AuditEvent{retired}); err != nil {
		t.Fatal(err)
	}
	current := svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}
	if err = j.Append(current); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	currentFrame, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	// Restore an old-generation sidecar and prepend its old frame to the
	// current-generation frame. Recovery must inspect the entire candidate and
	// preserve the synced current frame by rejecting this mixed generation.
	if err = os.WriteFile(file, append(staleFrame, currentFrame...), 0600); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", staleHead, 0600); err != nil {
		t.Fatal(err)
	}
	before, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	if reopened, openErr := openJournal(t, file, 4); !errors.Is(openErr, svc.ErrUnavailable) {
		if reopened != nil {
			_ = reopened.Close()
		}
		t.Fatalf("mixed-generation candidate reopened: %v", openErr)
	}
	after, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(before, after) {
		t.Fatal("recovery truncated a candidate before validating all generations")
	}
}

func TestDenialJournalRejectsSidecarCorruption(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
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
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("corrupted head sidecar reopened: %v", err)
	}
}

func TestDenialJournalRejectsHeadRollback(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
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
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("rolled-back checkpoint reopened: %v", err)
	}
}

func TestDenialJournalRejectsConsistentJournalAndHeadRollback(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	oldJournal, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	oldHead, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file, oldJournal, 0600); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", oldHead, 0600); err != nil {
		t.Fatal(err)
	}
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("paired rollback passed the independent monotonic checkpoint: %v", err)
	}
}

// TestDenialJournalRejectsForgedCheckpointPrefix forges the retained checkpoint
// digest in an ahead-journal state (more frames than the checkpoint). The
// recovery must authenticate the retained prefix at its exact sequence position
// and fence reopen instead of re-syncing the head forward.
func TestDenialJournalRejectsForgedCheckpointPrefix(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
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
	// Forge the checkpoint: keep sequence and event ID, corrupt the digest.
	var rec struct {
		Generation uint64 `json:"g"`
		Sequence   uint64 `json:"s"`
		EventID    uint64 `json:"e"`
		Digest     string `json:"d"`
	}
	if err = json.Unmarshal(headAfterFirst, &rec); err != nil {
		t.Fatal(err)
	}
	digest, err := hex.DecodeString(rec.Digest)
	if err != nil {
		t.Fatal(err)
	}
	digest[0] ^= 0xff
	rec.Digest = hex.EncodeToString(digest)
	forged, err := json.Marshal(rec)
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", forged, 0600); err != nil {
		t.Fatal(err)
	}
	cp := journalCheckpoint(t, file)
	cp.mu.Lock()
	protected := cp.value
	copy(protected.Head.Digest[:], digest)
	cp.value = protected
	cp.mu.Unlock()
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("forged checkpoint prefix was accepted: %v", err)
	}
}

// TestDenialJournalRejectsTornHeadWrite leaves a truncated, non-parseable
// checkpoint and verifies reopen fences rather than treating it as a fresh
// provision.
func TestDenialJournalRejectsTornHeadWrite(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", []byte(`{"g":0,"s":`), 0600); err != nil {
		t.Fatal(err)
	}
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("torn head write reopened: %v", err)
	}
}

// TestDenialJournalRecoveryResyncsHeadImmediately verifies the ahead-journal
// recovery rewrites the retained head on reopen, rather than relying on the
// next append to do so. Removing the recovery head rewrite makes this fail.
func TestDenialJournalRecoveryResyncsHeadImmediately(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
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
	// Simulate an interrupted append: the journal is ahead of the head.
	if err = os.WriteFile(file+".head", headAfterFirst, 0600); err != nil {
		t.Fatal(err)
	}
	j, err = openJournal(t, file, 4)
	if err != nil {
		t.Fatalf("interrupted append fenced restart: %v", err)
	}
	defer j.Close()
	rehead, err := os.ReadFile(file + ".head")
	if err != nil {
		t.Fatal(err)
	}
	var rec struct {
		Sequence uint64 `json:"s"`
		EventID  uint64 `json:"e"`
	}
	if err = json.Unmarshal(rehead, &rec); err != nil || rec.Sequence != 2 || rec.EventID != 2 {
		t.Fatalf("recovery did not re-sync the head forward: %s", rehead)
	}
}

// TestDenialJournalMigratesParentFormat verifies the reader accepts a
// parent-format (flat AuditRecord frame, {Sequence,EventID,Digest} head) file
// pair written before the generation envelope, and continues in the current
// format.
func TestDenialJournalMigratesParentFormat(t *testing.T) {
	file := newJournalFiles(t)
	at := time.Unix(20, 0).UTC()
	event := svc.DiscordAudit{At: at, Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
	// The parent serialized Decision unconditionally (before omitempty).
	type legacyEvent struct {
		ID                        uint64
		At                        time.Time
		RequestID, Actor, Subject string
		Action, Outcome, Reason   string
		Release                   [3]svc.AuditRelease
		Decision                  string
	}
	eventJSON, err := json.Marshal(legacyEvent{ID: 1, At: at, RequestID: event.RequestID,
		Actor: event.Actor, Subject: event.Subject, Action: event.Action, Outcome: event.Outcome,
		Reason: event.Reason, Decision: event.Decision})
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(make([]byte, 32))
	_, _ = h.Write(eventJSON)
	var hash [32]byte
	copy(hash[:], h.Sum(nil))
	type legacyRecord struct {
		legacyEvent
		Previous, Hash [32]byte
	}
	recordJSON, err := json.Marshal(legacyRecord{
		legacyEvent: legacyEvent{ID: 1, At: at, RequestID: event.RequestID, Actor: event.Actor,
			Subject: event.Subject, Action: event.Action, Outcome: event.Outcome, Reason: event.Reason,
			Decision: event.Decision},
		Previous: [32]byte{}, Hash: hash,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file, append(recordJSON, '\n'), 0600); err != nil {
		t.Fatal(err)
	}
	headJSON, err := json.Marshal(struct {
		Sequence, EventID uint64
		Digest            string
	}{1, 1, hex.EncodeToString(hash[:])})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", headJSON, 0600); err != nil {
		t.Fatal(err)
	}
	cp := journalCheckpoint(t, file)
	cp.mu.Lock()
	cp.value = svc.JournalCheckpoint{Generation: 0, Head: svc.AuditAnchor{Sequence: 1, EventID: 1, Digest: hash}}
	cp.mu.Unlock()
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatalf("parent-format journal rejected: %v", err)
	}
	defer j.Close()
	entries, err := j.Entries()
	if err != nil || len(entries) != 1 || entries[0].DiscordAudit != event {
		t.Fatalf("migrated entries differ: %v, %d", err, len(entries))
	}
	// A subsequent append uses the current format and remains recoverable after
	// a close/reopen, not merely in the writer's in-memory cache.
	if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}); err != nil {
		t.Fatalf("append after migration failed: %v", err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	j, err = openJournal(t, file, 4)
	if err != nil {
		t.Fatalf("reopen after migrated-format append failed: %v", err)
	}
	defer j.Close()
	entries, err = j.Entries()
	if err != nil || len(entries) != 2 || entries[0].ID != 1 || entries[1].ID != 2 {
		t.Fatalf("reopened migrated journal entries=%v err=%v", entries, err)
	}
}

func TestDenialJournalMigratesFlatFrameBeforeDecisionFieldExisted(t *testing.T) {
	file := newJournalFiles(t)
	at := time.Unix(20, 0).UTC()
	// This is the flat record schema before Decision existed. Its stored digest
	// must not be interpreted using either the current envelope or the later
	// parent schema that serialized Decision as an empty string.
	type oldEvent struct {
		ID                        uint64
		At                        time.Time
		RequestID, Actor, Subject string
		Action, Outcome, Reason   string
		Release                   [3]svc.AuditRelease
	}
	event := oldEvent{ID: 1, At: at, Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
	eventJSON, err := json.Marshal(event)
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(make([]byte, 32))
	_, _ = h.Write(eventJSON)
	var digest [32]byte
	copy(digest[:], h.Sum(nil))
	type oldRecord struct {
		oldEvent
		Previous, Hash [32]byte
	}
	recordJSON, err := json.Marshal(oldRecord{oldEvent: event, Hash: digest})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file, append(recordJSON, '\n'), 0600); err != nil {
		t.Fatal(err)
	}
	head, err := json.Marshal(struct {
		Sequence, EventID uint64
		Digest            string
	}{1, 1, hex.EncodeToString(digest[:])})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(file+".head", head, 0600); err != nil {
		t.Fatal(err)
	}
	checkpoint := journalCheckpoint(t, file)
	checkpoint.mu.Lock()
	checkpoint.value = svc.JournalCheckpoint{Head: svc.AuditAnchor{Sequence: 1, EventID: 1, Digest: digest}}
	checkpoint.mu.Unlock()
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatalf("pre-Decision flat frame rejected: %v", err)
	}
	defer j.Close()
	entries, err := j.Entries()
	if err != nil || len(entries) != 1 || entries[0].ID != 1 || entries[0].Reason != "bad_proof" {
		t.Fatalf("pre-Decision flat record changed: entries=%v err=%v", entries, err)
	}
}

func TestDenialJournalRejectsEmptyProvisioningPair(t *testing.T) {
	file := filepath.Join(t.TempDir(), "empty-journal")
	if err := os.WriteFile(file, nil, 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(file+".head", nil, 0600); err != nil {
		t.Fatal(err)
	}
	checkpoint := &testJournalCheckpoint{value: svc.JournalCheckpoint{Generation: 0}}
	if j, err := svc.OpenDenialJournal(file, 4, checkpoint); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("empty journal and head reopened as a fresh store: %v", err)
	}
}

func TestDenialJournalValidatesFrameSequence(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	changed := bytes.Replace(raw, []byte(`"s":1`), []byte(`"s":2`), 1)
	if bytes.Equal(changed, raw) {
		t.Fatal("fixture did not contain the frame sequence")
	}
	if err = os.WriteFile(file, changed, 0600); err != nil {
		t.Fatal(err)
	}
	if j, err = openJournal(t, file, 4); !errors.Is(err, svc.ErrUnavailable) {
		if j != nil {
			_ = j.Close()
		}
		t.Fatalf("journal accepted a skipped frame sequence: %v", err)
	}
}

func TestDenialJournalReplacesHeadAtomically(t *testing.T) {
	file := newJournalFiles(t)
	j, err := openJournal(t, file, 4)
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = j.Close() }()
	if err = j.Append(svc.AuditEvent{ID: 1, DiscordAudit: journalDenial(20)}); err != nil {
		t.Fatal(err)
	}
	priorPath := file + ".head-prior"
	if err := os.Rename(file+".head", priorPath); err != nil {
		t.Fatalf("retain prior head: %v", err)
	}
	defer os.Remove(priorPath)
	if err := os.Mkdir(file+".head", 0700); err != nil {
		t.Fatalf("inject head replacement failure: %v", err)
	}
	before, err := os.ReadFile(priorPath)
	if err != nil {
		t.Fatal(err)
	}
	if err = j.Append(svc.AuditEvent{ID: 2, DiscordAudit: journalDenial(21)}); !errors.Is(err, svc.ErrUnavailable) {
		t.Fatalf("append unexpectedly replaced obstructed head: %v", err)
	}
	stillPrior, err := os.ReadFile(priorPath)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(stillPrior, before) {
		t.Fatal("head update changed the prior checkpoint's hard-linked contents")
	}
	if err = os.Remove(file + ".head"); err != nil {
		t.Fatal(err)
	}
	if err = os.Rename(priorPath, file+".head"); err != nil {
		t.Fatal(err)
	}
	if err = j.Close(); err != nil {
		t.Fatal(err)
	}
	if j, err = openJournal(t, file, 4); err != nil {
		t.Fatalf("retained checkpoint could not recover the append: %v", err)
	}
	entries, err := j.Entries()
	if err != nil || len(entries) != 2 {
		t.Fatalf("recovery lost append after replacement failure: %v, %d", err, len(entries))
	}
	_ = j.Close()
}
