package service

import (
	"bufio"
	"bytes"
	"context"
	"encoding/hex"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"
)

// FileDenialJournal uses one pre-provisioned private local file outside the
// database's storage and failure domain, a replace-atomic local head, and a
// required independently protected JournalCheckpointStore. One process owns
// the files. A partial frame,
// integrity failure, truncated tail, empty file or failed sync fences the
// journal pending recovery. The local head mirrors the external checkpoint but
// never authorizes or replaces it.
type FileDenialJournal struct {
	operations  chan struct{}
	file        denialJournalFile
	headPath    string
	memory      *MemoryDenialJournal
	generation  uint64      // monotonic, advances only on retirement
	head        AuditAnchor // latest anchor within the current generation
	retired     AuditAnchor // last old-generation anchor from protected storage
	broken      bool
	checkpoint  JournalCheckpointStore
	replaceHead func(source, destination, directory string) error
}

// denialJournalFile is the small owned file surface used by recovery and
// append. Keeping it explicit lets the recovery test observe the durability
// barrier without replacing filesystem behavior in production.
type denialJournalFile interface {
	Read([]byte) (int, error)
	Write([]byte) (int, error)
	Sync() error
	Seek(int64, int) (int64, error)
	Truncate(int64) error
	Close() error
	Stat() (os.FileInfo, error)
}

// JournalCheckpointStore must be backed by independently protected monotonic
// storage (for example a separate access-controlled database or hardware
// monotonic service). A sibling file is not an acceptable implementation.
type JournalCheckpoint struct {
	Generation uint64
	Head       AuditAnchor
	// Retired is the protected terminal anchor of the generation removed by
	// the latest retirement. Recovery compares every old frame to this value;
	// neither a replaceable sidecar nor a truncated file authorizes deletion.
	Retired AuditAnchor
}

// Implementations must honor cancellation and deadlines for both operations.
// Advance is an atomic compare-and-swap. An error may leave its outcome
// uncertain, in which case the file owner fences and reopen reconciles it.
type JournalCheckpointStore interface {
	Load(context.Context) (JournalCheckpoint, error)
	Advance(ctx context.Context, expected, next JournalCheckpoint) error
}

const journalOperationTimeout = 5 * time.Second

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

func OpenDenialJournal(path string, limit int, checkpoint JournalCheckpointStore) (*FileDenialJournal, error) {
	return openDenialJournal(path, limit, checkpoint, replaceJournalHead)
}

func openDenialJournal(path string, limit int, checkpoint JournalCheckpointStore, replaceHead func(string, string, string) error) (*FileDenialJournal, error) {
	if limit < 1 || limit > 65536 {
		return nil, ErrUnavailable
	}
	if checkpoint == nil {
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
	j := &FileDenialJournal{file: f, headPath: headPath, memory: NewMemoryDenialJournal(limit), checkpoint: checkpoint, replaceHead: replaceHead, operations: newJournalGate()}
	opened, statErr := f.Stat()
	if statErr != nil || !os.SameFile(info, opened) || !j.load() {
		_ = f.Close()
		return nil, ErrUnavailable
	}
	return j, nil
}

// parseFrame decodes one on-disk frame body (without its trailing newline),
// accepting the current envelope and both flat parent formats. The legacy
// value identifies which canonical audit encoding must verify the record hash.
const (
	currentFrame byte = iota
	parentFrameWithDecision
	parentFrameBeforeDecision
)

func parseFrame(body []byte) (generation, sequence uint64, record AuditRecord, legacy byte, ok bool) {
	var env journalFrame
	if err := json.Unmarshal(body, &env); err == nil && env.Record.ID != 0 {
		canonical, err := json.Marshal(env)
		if err != nil || !bytes.Equal(body, canonical) {
			return 0, 0, AuditRecord{}, currentFrame, false
		}
		if env.Sequence == 0 {
			return 0, 0, AuditRecord{}, currentFrame, false
		}
		return env.Generation, env.Sequence, env.Record, currentFrame, true
	}
	var rec AuditRecord
	if err := json.Unmarshal(body, &rec); err == nil && rec.ID != 0 {
		canonical, err := marshalPreDecisionRecord(rec)
		if err == nil && bytes.Equal(body, canonical) {
			return 0, 0, rec, parentFrameBeforeDecision, true
		}
		canonical, err = marshalLegacyRecord(rec)
		if err == nil && bytes.Equal(body, canonical) {
			return 0, 0, rec, parentFrameWithDecision, true
		}
		return 0, 0, AuditRecord{}, currentFrame, false
	}
	return 0, 0, AuditRecord{}, currentFrame, false
}

// load reads the independently protected monotonic checkpoint, then rebuilds the journal
// chain from the current generation's zero anchor and verifies it against the
// checkpoint. It recovers a durable append whose local sidecar lagged and
// finishes retirement only when the independent generation advanced. The checkpoint prefix
// is authenticated at its exact sequence position, so a forged or rolled-back
// head that does not match the recomputed chain fences reopen.
func (j *FileDenialJournal) load() bool {
	ctx, cancel := context.WithTimeout(context.Background(), journalOperationTimeout)
	defer cancel()
	protected, err := j.checkpoint.Load(ctx)
	if err != nil {
		return false
	}
	generation, localHead, ok := j.readHead()
	if !ok {
		return false
	}
	if generation > protected.Generation {
		return false
	}
	j.retired = protected.Retired
	if generation < protected.Generation {
		// The independent checkpoint proves retirement advanced, but it does not
		// authorize discarding arbitrary bytes. Validate the complete old-generation
		// candidate before finishing a possibly interrupted truncation.
		candidate, valid := j.retirementCandidate(generation)
		if protected.Generation != generation+1 || protected.Head != (AuditAnchor{}) || !valid || candidate != protected.Retired || candidate != localHead {
			return false
		}
		if j.writeHead(protected.Generation, protected.Head) != nil || j.resetFile() != nil {
			return false
		}
		j.generation = protected.Generation
		return true
	}
	if localHead.Sequence > protected.Head.Sequence ||
		localHead.Sequence == protected.Head.Sequence && localHead != protected.Head {
		return false
	}
	checkpoint := protected.Head
	if localHead.Sequence == 0 && localHead != (AuditAnchor{}) {
		return false
	}
	j.generation = generation
	j.head = AuditAnchor{}
	checkpointVerified := checkpoint.Sequence == 0
	rd := bufio.NewReaderSize(j.file, 4096)
	staleRetiredFrames := false
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			break
		}
		if err != nil {
			return false
		}
		frameGeneration, frameSequence, record, legacy, ok := parseFrame(frame[:len(frame)-1])
		if !ok {
			return false
		}
		if frameGeneration != generation {
			if frameGeneration < generation && checkpoint.Sequence == 0 && localHead == checkpoint {
				staleRetiredFrames = true
				break
			}
			return false
		}
		if legacy != currentFrame {
			frameSequence = j.head.Sequence + 1
		}
		if frameSequence != j.head.Sequence+1 {
			return false
		}
		if record.ID <= j.head.EventID || !validAuditEvent(record.DiscordAudit) || record.Outcome != "deny" ||
			j.head.Sequence >= uint64(j.memory.limit) || j.memory.Append(record.AuditEvent) != nil {
			return false
		}
		var recomputed AuditRecord
		switch legacy {
		case parentFrameWithDecision:
			recomputed = legacyAuditRecord(j.head, record.AuditEvent)
		case parentFrameBeforeDecision:
			recomputed = preDecisionAuditRecord(j.head, record.AuditEvent)
		default:
			recomputed = auditRecord(j.head, record.AuditEvent)
		}
		if record != recomputed {
			return false
		}
		j.head = AuditAnchor{j.head.Sequence + 1, record.ID, record.Hash}
		if j.head.Sequence == localHead.Sequence && j.head != localHead {
			return false
		}
		if j.head.Sequence == checkpoint.Sequence {
			if j.head.EventID != checkpoint.EventID || j.head.Digest != checkpoint.Digest {
				return false
			}
			checkpointVerified = true
		}
	}
	if staleRetiredFrames {
		// The independent monotonic store proves retirement was committed; inspect
		// every stale frame before dropping anything, including frames after the
		// first old-generation frame.
		if generation == 0 {
			return false
		}
		candidate, valid := j.retirementCandidate(generation - 1)
		if !valid || candidate != protected.Retired {
			return false
		}
		return j.resetFile() == nil
	}
	if !checkpointVerified {
		// The journal ended before the retained checkpoint position: the head
		// claims frames the journal no longer holds.
		return false
	}
	if j.head.Sequence > checkpoint.Sequence {
		// Frames beyond independently protected state are uncommitted. They are
		// never blessed by a local sidecar or truncated automatically.
		return false
	}
	if j.head != checkpoint || j.file.Sync() != nil {
		return false
	}
	if localHead != checkpoint {
		return j.writeHead(generation, checkpoint) == nil
	}
	return true
}

func (j *FileDenialJournal) retirementCandidate(generation uint64) (AuditAnchor, bool) {
	if _, err := j.file.Seek(0, io.SeekStart); err != nil {
		return AuditAnchor{}, false
	}
	defer j.file.Seek(0, io.SeekEnd)
	var head AuditAnchor
	count := 0
	rd := bufio.NewReaderSize(j.file, 4096)
	for {
		frame, err := rd.ReadSlice('\n')
		if err == io.EOF && len(frame) == 0 {
			return head, count > 0 || count == 0 && head == (AuditAnchor{})
		}
		if err != nil {
			return AuditAnchor{}, false
		}
		frameGeneration, sequence, record, legacy, ok := parseFrame(frame[:len(frame)-1])
		if !ok || frameGeneration != generation || legacy == currentFrame && sequence != head.Sequence+1 ||
			record.ID <= head.EventID || !validAuditEvent(record.DiscordAudit) || record.Outcome != "deny" ||
			count >= j.memory.limit {
			return AuditAnchor{}, false
		}
		if legacy != currentFrame {
			sequence = head.Sequence + 1
		}
		if sequence != head.Sequence+1 {
			return AuditAnchor{}, false
		}
		var recomputed AuditRecord
		switch legacy {
		case parentFrameWithDecision:
			recomputed = legacyAuditRecord(head, record.AuditEvent)
		case parentFrameBeforeDecision:
			recomputed = preDecisionAuditRecord(head, record.AuditEvent)
		default:
			recomputed = auditRecord(head, record.AuditEvent)
		}
		if record != recomputed {
			return AuditAnchor{}, false
		}
		head = AuditAnchor{Sequence: head.Sequence + 1, EventID: record.ID, Digest: record.Hash}
		count++
	}
}

func (j *FileDenialJournal) readHead() (uint64, AuditAnchor, bool) {
	info, err := os.Lstat(j.headPath)
	if err != nil || !info.Mode().IsRegular() || info.Size() < 1 || info.Size() > 4096 {
		return 0, AuditAnchor{}, false
	}
	f, err := os.Open(j.headPath)
	if err != nil {
		return 0, AuditAnchor{}, false
	}
	opened, statErr := f.Stat()
	if statErr != nil || !os.SameFile(info, opened) {
		_ = f.Close()
		return 0, AuditAnchor{}, false
	}
	raw, err := io.ReadAll(io.LimitReader(f, 4097))
	closeErr := f.Close()
	if err != nil || closeErr != nil || len(raw) != int(info.Size()) || len(raw) > 4096 {
		return 0, AuditAnchor{}, false
	}
	// Current format: {g, s, e, d}.
	var rec journalHead
	if json.Unmarshal(raw, &rec) == nil && rec.Digest != "" {
		canonical, err := json.Marshal(rec)
		if err != nil || !bytes.Equal(raw, canonical) || rec.Sequence == 0 && (rec.EventID != 0 || rec.Digest != strings.Repeat("0", 64)) || rec.Sequence > 0 && rec.EventID == 0 {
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
	// Parent format: {Sequence, EventID, Digest} with generation 0.
	var legacy struct {
		Sequence, EventID uint64
		Digest            string
	}
	if json.Unmarshal(raw, &legacy) == nil && legacy.Digest != "" {
		canonical, err := json.Marshal(legacy)
		if err != nil || !bytes.Equal(raw, canonical) || legacy.Sequence == 0 && legacy.EventID != 0 || legacy.Sequence > 0 && legacy.EventID == 0 {
			return 0, AuditAnchor{}, false
		}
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
	if err := j.replaceHead(tmpName, j.headPath, dir); err != nil {
		return err
	}
	keep = true
	return nil
}

func (j *FileDenialJournal) Append(e AuditEvent) error {
	<-j.operations
	defer func() { j.operations <- struct{}{} }()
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
	currentCheckpoint := JournalCheckpoint{Generation: j.generation, Head: j.head, Retired: j.retired}
	ctx, cancel := context.WithTimeout(context.Background(), journalOperationTimeout)
	defer cancel()
	if j.checkpoint.Advance(ctx, currentCheckpoint, JournalCheckpoint{Generation: j.generation, Head: next, Retired: j.retired}) != nil {
		j.broken = true
		return ErrUnavailable
	}
	if j.writeHead(j.generation, next) != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.head = next
	j.memory.entries = append(j.memory.entries, e)
	return nil
}

func (j *FileDenialJournal) Entries() ([]AuditEvent, error) {
	return j.EntriesContext(context.Background())
}

func (j *FileDenialJournal) EntriesContext(ctx context.Context) ([]AuditEvent, error) {
	if !takeJournalGate(ctx, j.operations) {
		return nil, ErrUnavailable
	}
	defer func() { j.operations <- struct{}{} }()
	if j.broken {
		return nil, ErrUnavailable
	}
	return slices.Clone(j.memory.entries), nil
}

func (j *FileDenialJournal) Close() error {
	<-j.operations
	defer func() { j.operations <- struct{}{} }()
	j.broken = true
	return j.file.Close()
}

func (j *FileDenialJournal) Retire(expected []AuditEvent) error {
	return j.RetireContext(context.Background(), expected)
}

func (j *FileDenialJournal) RetireContext(ctx context.Context, expected []AuditEvent) error {
	ctx, cancel := context.WithTimeout(ctx, journalOperationTimeout)
	defer cancel()
	if !takeJournalGate(ctx, j.operations) {
		return ErrUnavailable
	}
	if j.broken || !slices.Equal(j.memory.entries, expected) {
		j.operations <- struct{}{}
		return ErrUnavailable
	}
	// Local file operations may remain in the kernel after the caller's
	// deadline. The worker keeps exclusive ownership until they finish.
	done := make(chan error, 1)
	go func() {
		defer func() { j.operations <- struct{}{} }()
		done <- j.retireOwned(ctx)
	}()
	select {
	case err := <-done:
		return err
	case <-ctx.Done():
		return ErrUnavailable
	}
}

func (j *FileDenialJournal) retireOwned(ctx context.Context) error {
	if ctx.Err() != nil {
		return ErrUnavailable
	}
	// Advance the monotonic generation before truncating so an interrupted
	// retirement is recoverable on reopen: the stale frames carry the old
	// generation and are discarded.
	oldCheckpoint := JournalCheckpoint{Generation: j.generation, Head: j.head, Retired: j.retired}
	newCheckpoint := JournalCheckpoint{Generation: j.generation + 1, Head: AuditAnchor{}, Retired: j.head}
	if j.checkpoint.Advance(ctx, oldCheckpoint, newCheckpoint) != nil ||
		j.writeHead(newCheckpoint.Generation, newCheckpoint.Head) != nil || j.resetFile() != nil {
		j.broken = true
		return ErrUnavailable
	}
	j.generation++
	j.head = AuditAnchor{}
	j.retired = newCheckpoint.Retired
	j.memory.entries = nil
	return nil
}

func (j *FileDenialJournal) resetFile() error {
	if err := j.file.Truncate(0); err != nil {
		return err
	}
	if err := j.file.Sync(); err != nil {
		return err
	}
	_, err := j.file.Seek(0, io.SeekStart)
	return err
}
