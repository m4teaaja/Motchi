package service

import (
	"bufio"
	"bytes"
	"encoding/json"
	"io"
	"os"
	"slices"
	"sync"
)

// FileDenialJournal uses one pre-provisioned, private local file outside the
// database's storage and failure domain. One process owns the file. A partial
// frame, integrity failure or failed sync fences the journal pending recovery.
type FileDenialJournal struct {
	mu     sync.Mutex
	file   *os.File
	memory *MemoryDenialJournal
	head   AuditAnchor
	broken bool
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
	j := &FileDenialJournal{file: f, memory: NewMemoryDenialJournal(limit)}
	opened, err := f.Stat()
	if err != nil || !os.SameFile(info, opened) || !j.load() {
		_ = f.Close()
		return nil, ErrUnavailable
	}
	return j, nil
}

func (j *FileDenialJournal) load() bool {
	rd := bufio.NewReaderSize(j.file, 4096)
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			return true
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
	j.head = AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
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
	if j.file.Truncate(0) != nil || j.file.Sync() != nil {
		j.broken = true
		return ErrUnavailable
	}
	if _, err := j.file.Seek(0, io.SeekStart); err != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.head = AuditAnchor{}
	j.memory.entries = nil
	return nil
}
