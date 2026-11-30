package service

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"encoding/json"
	"io"
	"os"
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
	headFile   *os.File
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
	hf, err := os.OpenFile(headPath, os.O_RDWR, 0)
	if err != nil {
		_ = f.Close()
		return nil, ErrUnavailable
	}
	j := &FileDenialJournal{file: f, headFile: hf, memory: NewMemoryDenialJournal(limit)}
	opened, statErr := f.Stat()
	headOpened, headStatErr := hf.Stat()
	if statErr != nil || headStatErr != nil || !os.SameFile(info, opened) || !os.SameFile(headInfo, headOpened) || !j.load() {
		_ = f.Close()
		_ = hf.Close()
		return nil, ErrUnavailable
	}
	return j, nil
}

// load reads the retained monotonic checkpoint, then rebuilds the journal
// chain from the current generation's zero anchor and verifies it against the
// checkpoint. It recovers the two recoverable crash boundaries: a journal ahead
// of the checkpoint (interrupted append, re-synced forward) and frames from an
// older generation (interrupted retirement, truncated).
func (j *FileDenialJournal) load() bool {
	generation, checkpoint, ok := j.readHead()
	if !ok {
		return false
	}
	j.generation = generation
	j.head = AuditAnchor{}
	rd := bufio.NewReaderSize(j.file, 4096)
	stale := false
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			break
		}
		var env journalFrame
		if err != nil || json.Unmarshal(frame, &env) != nil {
			return false
		}
		if env.Generation != generation {
			if env.Generation < generation {
				stale = true
				break
			}
			return false
		}
		record := env.Record
		if env.Sequence != j.head.Sequence+1 || record.ID <= j.head.EventID ||
			!validAuditEvent(record.DiscordAudit) || record.Outcome != "deny" ||
			record != auditRecord(j.head, record.AuditEvent) || j.head.Sequence >= uint64(j.memory.limit) ||
			j.memory.Append(record.AuditEvent) != nil {
			return false
		}
		canonical, err := json.Marshal(env)
		if err != nil || !bytes.Equal(frame[:len(frame)-1], canonical) {
			return false
		}
		j.head = AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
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
	if j.head.Sequence > checkpoint.Sequence {
		// The journal is ahead of the retained checkpoint: an append was
		// interrupted before its head sync. Re-sync the head forward.
		return j.writeHead(generation, j.head) == nil
	}
	return j.head.Sequence == checkpoint.Sequence && j.head.EventID == checkpoint.EventID && j.head.Digest == checkpoint.Digest
}

func (j *FileDenialJournal) readHead() (uint64, AuditAnchor, bool) {
	if _, err := j.headFile.Seek(0, io.SeekStart); err != nil {
		return 0, AuditAnchor{}, false
	}
	raw, err := io.ReadAll(io.LimitReader(j.headFile, 4096))
	if err != nil {
		return 0, AuditAnchor{}, false
	}
	if len(raw) == 0 {
		// A freshly provisioned, empty journal and head pair.
		return 0, AuditAnchor{}, true
	}
	var rec journalHead
	if json.Unmarshal(raw, &rec) != nil {
		return 0, AuditAnchor{}, false
	}
	digest, err := hex.DecodeString(rec.Digest)
	if err != nil || len(digest) != 32 {
		return 0, AuditAnchor{}, false
	}
	var d [32]byte
	copy(d[:], digest)
	return rec.Generation, AuditAnchor{Sequence: rec.Sequence, EventID: rec.EventID, Digest: d}, true
}

func (j *FileDenialJournal) writeHead(generation uint64, head AuditAnchor) error {
	rec := journalHead{Generation: generation, Sequence: head.Sequence, EventID: head.EventID, Digest: hex.EncodeToString(head.Digest[:])}
	raw, err := json.Marshal(rec)
	if err != nil {
		return err
	}
	if err := j.headFile.Truncate(0); err != nil {
		return err
	}
	if _, err := j.headFile.Seek(0, io.SeekStart); err != nil {
		return err
	}
	if _, err := j.headFile.Write(raw); err != nil {
		return err
	}
	return j.headFile.Sync()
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
	err := j.file.Close()
	if j.headFile != nil {
		if herr := j.headFile.Close(); err == nil {
			err = herr
		}
	}
	return err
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
