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
// that records the journal head anchor and count. One process owns both. A
// partial frame, integrity failure, truncated tail, empty file or failed sync
// fences the journal pending recovery. The head file is the owned QA stand-in
// for an externally protected checkpoint holder.
type FileDenialJournal struct {
	mu       sync.Mutex
	file     *os.File
	headFile *os.File
	memory   *MemoryDenialJournal
	head     AuditAnchor
	broken   bool
}

// denialJournalHeadSuffix names the independently retained head record.
const denialJournalHeadSuffix = ".head"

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

// load reads the journal frames and verifies the recomputed head and count
// against the independently retained head record before the journal is usable.
func (j *FileDenialJournal) load() bool {
	rd := bufio.NewReaderSize(j.file, 4096)
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			break
		}
		var record AuditRecord
		if err != nil || json.Unmarshal(frame, &record) != nil ||
			record.ID <= j.head.EventID || !validAuditEvent(record.DiscordAudit) || record.Outcome != "deny" ||
			record != auditRecord(j.head, record.AuditEvent) || j.head.Sequence >= uint64(j.memory.limit) ||
			j.memory.Append(record.AuditEvent) != nil {
			return false
		}
		canonical, err := json.Marshal(record)
		if err != nil || !bytes.Equal(frame[:len(frame)-1], canonical) {
			return false
		}
		j.head = AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
	}
	expected, ok := j.readHead()
	if !ok || expected != j.head {
		return false
	}
	return true
}

func (j *FileDenialJournal) readHead() (AuditAnchor, bool) {
	if _, err := j.headFile.Seek(0, io.SeekStart); err != nil {
		return AuditAnchor{}, false
	}
	raw, err := io.ReadAll(io.LimitReader(j.headFile, 4096))
	if err != nil {
		return AuditAnchor{}, false
	}
	if len(raw) == 0 {
		// A freshly provisioned, empty journal and head pair.
		return AuditAnchor{}, true
	}
	var rec struct {
		Sequence, EventID uint64
		Digest            string
	}
	if json.Unmarshal(raw, &rec) != nil {
		return AuditAnchor{}, false
	}
	digest, err := hex.DecodeString(rec.Digest)
	if err != nil || len(digest) != 32 {
		return AuditAnchor{}, false
	}
	var d [32]byte
	copy(d[:], digest)
	return AuditAnchor{Sequence: rec.Sequence, EventID: rec.EventID, Digest: d}, true
}

func (j *FileDenialJournal) writeHead(head AuditAnchor) error {
	rec := struct {
		Sequence, EventID uint64
		Digest            string
	}{head.Sequence, head.EventID, hex.EncodeToString(head.Digest[:])}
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
	frame, err := json.Marshal(record)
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
	if j.writeHead(next) != nil {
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
	if j.file.Truncate(0) != nil || j.file.Sync() != nil {
		j.broken = true
		return ErrUnavailable
	}
	if _, err := j.file.Seek(0, io.SeekStart); err != nil {
		j.broken = true
		return ErrUnavailable
	}
	if err := j.writeHead(AuditAnchor{}); err != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.head = AuditAnchor{}
	j.memory.entries = nil
	return nil
}
