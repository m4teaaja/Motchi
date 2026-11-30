package service

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"slices"
	"sync"
)

// FileDenialJournal uses one pre-provisioned, private local file outside the
// database's storage and failure domain, plus a separately retained head file
// that records a monotonic checkpoint. One process owns both. A partial frame,
// integrity failure, truncated tail, empty file or failed sync fences the
// journal pending recovery. The head file is the owned QA stand-in for an
// externally protected checkpoint holder: it carries a monotonic generation
// that advances only on retirement, so interrupted append and retirement
// transitions are recoverable on reopen instead of fencing forever.
type FileDenialJournal struct {
	mu         sync.Mutex
	file       *os.File
	headPath   string
	memory     *MemoryDenialJournal
	generation uint64      // monotonic, advances only on retirement
	head       AuditAnchor // latest anchor within the current generation
	broken     bool
}

// denialJournalHeadSuffix names the independently retained head record.
const denialJournalHeadSuffix = ".head"

// journalFrame is the on-disk envelope. Generation and sequence make the
// append and retirement transitions recoverable: a frame from an older
// generation is a retired tail (interrupted retirement), while a frame ahead
// of the retained checkpoint is an interrupted append.
type journalFrame struct {
	Generation uint64      `json:"g"`
	Sequence   uint64      `json:"s"`
	Record     AuditRecord `json:"r"`
}

// journalHead is the retained checkpoint record. Sequence counts the frames in
// the current generation.
type journalHead struct {
	Generation uint64 `json:"g"`
	Sequence   uint64 `json:"s"`
	EventID    uint64 `json:"e"`
	Digest     string `json:"d"`
}

func OpenDenialJournal(path string, limit int) (*FileDenialJournal, error) {
	if limit < 1 || limit > 65536 {
		return nil, ErrUnavailable
	}
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() {
		return nil, ErrUnavailable
	}
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return nil, ErrUnavailable
	}
	headPath := path + denialJournalHeadSuffix
	headInfo, err := os.Lstat(headPath)
	if err != nil || !headInfo.Mode().IsRegular() {
		_ = f.Close()
		return nil, ErrUnavailable
	}
	j := &FileDenialJournal{file: f, headPath: headPath, memory: NewMemoryDenialJournal(limit)}
	opened, statErr := f.Stat()
	if statErr != nil || !os.SameFile(info, opened) || !j.load() {
		_ = f.Close()
		return nil, ErrUnavailable
	}
	return j, nil
}

// parseFrame decodes one on-disk frame body (without its trailing newline),
// accepting both the current envelope (journalFrame) and the parent flat
// AuditRecord format. legacy reports the parent format, whose stored record
// hash used the pre-omitempty Decision serialization.
func parseFrame(body []byte) (generation uint64, record AuditRecord, legacy, ok bool) {
	var env journalFrame
	if err := json.Unmarshal(body, &env); err == nil && env.Record.ID != 0 {
		canonical, err := json.Marshal(env)
		if err != nil || !bytes.Equal(body, canonical) {
			return 0, AuditRecord{}, false, false
		}
		return env.Generation, env.Record, false, true
	}
	var rec AuditRecord
	if err := json.Unmarshal(body, &rec); err == nil && rec.ID != 0 {
		canonical, err := marshalLegacyRecord(rec)
		if err != nil || !bytes.Equal(body, canonical) {
			return 0, AuditRecord{}, false, false
		}
		return 0, rec, true, true
	}
	return 0, AuditRecord{}, false, false
}

// load reads the retained monotonic checkpoint, then rebuilds the journal
// chain from the current generation's zero anchor and verifies it against the
// checkpoint. It recovers the two recoverable crash boundaries: a journal ahead
// of the checkpoint (interrupted append, re-synced forward) and frames from an
// older generation (interrupted retirement, truncated). The checkpoint prefix
// is authenticated at its exact sequence position, so a forged or rolled-back
// head that does not match the recomputed chain fences reopen.
func (j *FileDenialJournal) load() bool {
	generation, checkpoint, ok := j.readHead()
	if !ok {
		return false
	}
	j.generation = generation
	j.head = AuditAnchor{}
	checkpointVerified := checkpoint.Sequence == 0
	rd := bufio.NewReaderSize(j.file, 4096)
	stale := false
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			break
		}
		if err != nil {
			return false
		}
		frameGeneration, record, legacy, ok := parseFrame(frame[:len(frame)-1])
		if !ok {
			return false
		}
		if frameGeneration != generation {
			if frameGeneration < generation {
				stale = true
				break
			}
			return false
		}
		if record.ID <= j.head.EventID || !validAuditEvent(record.DiscordAudit) || record.Outcome != "deny" ||
			j.head.Sequence >= uint64(j.memory.limit) || j.memory.Append(record.AuditEvent) != nil {
			return false
		}
		var recomputed AuditRecord
		if legacy {
			recomputed = legacyAuditRecord(j.head, record.AuditEvent)
		} else {
			recomputed = auditRecord(j.head, record.AuditEvent)
		}
		if record != recomputed {
			return false
		}
		j.head = AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
		if j.head.Sequence == checkpoint.Sequence {
			if j.head.EventID != checkpoint.EventID || j.head.Digest != checkpoint.Digest {
				return false
			}
			checkpointVerified = true
		}
	}
	if stale {
		// Retirement advanced the checkpoint past these frames; finish the
		// interrupted truncate and reopen at the retained checkpoint.
		if j.file.Truncate(0) != nil || j.file.Sync() != nil {
			return false
		}
		if _, err := j.file.Seek(0, io.SeekStart); err != nil {
			return false
		}
		j.head = AuditAnchor{}
		j.memory = NewMemoryDenialJournal(j.memory.limit)
		return true
	}
	if !checkpointVerified {
		// The journal ended before the retained checkpoint position: the head
		// claims frames the journal no longer holds.
		return false
	}
	if j.head.Sequence > checkpoint.Sequence {
		// The journal is ahead of the retained checkpoint: an append was
		// interrupted before its head sync. Re-sync the head forward.
		return j.writeHead(generation, j.head) == nil
	}
	return j.head.Sequence == checkpoint.Sequence && j.head.EventID == checkpoint.EventID && j.head.Digest == checkpoint.Digest
}

func (j *FileDenialJournal) readHead() (uint64, AuditAnchor, bool) {
	raw, err := os.ReadFile(j.headPath)
	if err != nil || len(raw) > 4096 {
		return 0, AuditAnchor{}, false
	}
	if len(raw) == 0 {
		// A freshly provisioned, empty journal and head pair.
		return 0, AuditAnchor{}, true
	}
	// Current format: {g, s, e, d}.
	var rec journalHead
	if json.Unmarshal(raw, &rec) == nil && rec.Digest != "" {
		digest, err := hex.DecodeString(rec.Digest)
		if err != nil || len(digest) != 32 {
			return 0, AuditAnchor{}, false
		}
		var d [32]byte
		copy(d[:], digest)
		return rec.Generation, AuditAnchor{Sequence: rec.Sequence, EventID: rec.EventID, Digest: d}, true
	}
	// Parent format: {Sequence, EventID, Digest} with generation 0.
	var legacy struct {
		Sequence, EventID uint64
		Digest            string
	}
	if json.Unmarshal(raw, &legacy) == nil && legacy.Digest != "" {
		digest, err := hex.DecodeString(legacy.Digest)
		if err != nil || len(digest) != 32 {
			return 0, AuditAnchor{}, false
		}
		var d [32]byte
		copy(d[:], digest)
		return 0, AuditAnchor{Sequence: legacy.Sequence, EventID: legacy.EventID, Digest: d}, true
	}
	return 0, AuditAnchor{}, false
}

func (j *FileDenialJournal) writeHead(generation uint64, head AuditAnchor) error {
	rec := journalHead{Generation: generation, Sequence: head.Sequence, EventID: head.EventID, Digest: hex.EncodeToString(head.Digest[:])}
	raw, err := json.Marshal(rec)
	if err != nil {
		return err
	}
	// Atomically replace the head: write and fsync a sibling temp file, then
	// rename it over the head. A torn write leaves the previous head intact
	// instead of a truncated or empty checkpoint.
	dir := filepath.Dir(j.headPath)
	tmp, err := os.CreateTemp(dir, filepath.Base(j.headPath)+".tmp-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	keep := false
	defer func() {
		_ = tmp.Close()
		if !keep {
			_ = os.Remove(tmpName)
		}
	}()
	if _, err := tmp.Write(raw); err != nil {
		return err
	}
	if err := tmp.Sync(); err != nil {
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, j.headPath); err != nil {
		return err
	}
	keep = true
	// Best-effort directory sync for rename durability; unavailable on some
	// platforms where a directory handle cannot be opened (e.g. Windows).
	if d, err := os.Open(dir); err == nil {
		_ = d.Sync()
		_ = d.Close()
	}
	return nil
}

func (j *FileDenialJournal) Append(e AuditEvent) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	if j.broken || e.ID == 0 || !validAuditEvent(e.DiscordAudit) || e.Outcome != "deny" {
		return ErrUnavailable
	}
	for _, prior := range j.memory.entries {
		if prior.ID == e.ID {
			if prior == e {
				return nil
			}
			return ErrUnavailable
		}
	}
	if e.ID <= j.head.EventID || len(j.memory.entries) >= j.memory.limit {
		return ErrUnavailable
	}
	record := auditRecord(j.head, e)
	env := journalFrame{Generation: j.generation, Sequence: j.head.Sequence + 1, Record: record}
	frame, err := json.Marshal(env)
	if err != nil {
		return ErrUnavailable
	}
	frame = append(frame, '\n')
	n, err := j.file.Write(frame)
	if err != nil || n != len(frame) || j.file.Sync() != nil {
		j.broken = true
		return ErrUnavailable
	}
	next := AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
	if j.writeHead(j.generation, next) != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.head = next
	j.memory.entries = append(j.memory.entries, e)
	return nil
}

func (j *FileDenialJournal) Entries() ([]AuditEvent, error) {
	j.mu.Lock()
	defer j.mu.Unlock()
	if j.broken {
		return nil, ErrUnavailable
	}
	return slices.Clone(j.memory.entries), nil
}

func (j *FileDenialJournal) Close() error {
	j.mu.Lock()
	defer j.mu.Unlock()
	j.broken = true
	return j.file.Close()
}

func (j *FileDenialJournal) Retire(expected []AuditEvent) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	if j.broken || !slices.Equal(j.memory.entries, expected) {
		return ErrUnavailable
	}
	// Advance the monotonic generation before truncating so an interrupted
	// retirement is recoverable on reopen: the stale frames carry the old
	// generation and are discarded.
	if j.writeHead(j.generation+1, AuditAnchor{}) != nil {
		j.broken = true
		return ErrUnavailable
	}
	if j.file.Truncate(0) != nil || j.file.Sync() != nil {
		j.broken = true
		return ErrUnavailable
	}
	if _, err := j.file.Seek(0, io.SeekStart); err != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.generation++
	j.head = AuditAnchor{}
	j.memory.entries = nil
	return nil
}
