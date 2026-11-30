package service

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"slices"
	"sync"
	"sync/atomic"
	"time"
)

const AuditRetention = 90 * 24 * time.Hour

// AuditWriter commits mandatory records and the caller's prepared state as one
// operation. A durable adapter must persist both in the same database transaction.
// apply is an infallible publication step for in-memory state under its owner lock.
type AuditWriter interface {
	Commit(context.Context, []DiscordAudit, func()) error
	PreserveDenials([]DiscordAudit) error
	AdmissionClosed() bool
}

// DenialJournal is independent of the primary transaction. Append must be
// durable before returning and idempotent by ID and exact event.
type DenialJournal interface {
	Append(AuditEvent) error
	Entries() ([]AuditEvent, error)
	// Retire resets only the exact reconciled journal after an external checkpoint.
	Retire([]AuditEvent) error
}

type AuditRelease struct {
	Channel                                                                  Channel
	Ordinal, RoleVersion                                                     int64
	TargetSHA256, SourceCommit, AssignmentSHA256, EvidenceSHA256, RoleSHA256 string
}

type AuditEvent struct {
	ID uint64
	DiscordAudit
}
type AuditAnchor struct {
	Sequence, EventID uint64
	Digest            [32]byte
}
type AuditRecord struct {
	AuditEvent
	Previous, Hash [32]byte
}

// AuditCheckpoint belongs in independently controlled storage.
type AuditCheckpoint struct {
	Prefix, Head AuditAnchor
	LastEventID  uint64
}

type AuditImage struct {
	Prefix, Head AuditAnchor
	Records      []AuditRecord
	LastEventID  uint64
}

func (image AuditImage) Checkpoint() AuditCheckpoint {
	return AuditCheckpoint{image.Prefix, image.Head, image.LastEventID}
}

// MemoryAudit is a deterministic single-replica adapter for owned QA. An
// external checkpoint must authenticate both ends of a restored image.
type MemoryAudit struct {
	mu              sync.Mutex
	journal         DenialJournal
	limit           int
	down, pending   bool
	closed          atomic.Bool
	journalFailures atomic.Uint64
	image           AuditImage
}

func NewMemoryAudit(limit int, journal DenialJournal) *MemoryAudit {
	a := &MemoryAudit{limit: limit, journal: journal}
	if journal == nil {
		a.pending = true
	} else {
		events, err := journal.Entries()
		a.pending = err != nil || len(events) != 0
		if err != nil {
			a.closed.Store(true)
		}
		// Reserve IDs already synced while the primary was down.
		for _, e := range events {
			a.image.LastEventID = max(a.image.LastEventID, e.ID)
		}
	}
	return a
}

func (a *MemoryAudit) SetUnavailable(down bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.down = down
}

func (a *MemoryAudit) AdmissionClosed() bool {
	return a.closed.Load()
}

// JournalFailures is a bounded operational signal with no request data.
func (a *MemoryAudit) JournalFailures() uint64 { return a.journalFailures.Load() }

func auditRecord(anchor AuditAnchor, e AuditEvent) AuditRecord {
	raw, _ := json.Marshal(e)
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(anchor.Digest[:])
	_, _ = h.Write(raw)
	var digest [32]byte
	copy(digest[:], h.Sum(nil))
	return AuditRecord{AuditEvent: e, Previous: anchor.Digest, Hash: digest}
}

func validAuditEvent(e DiscordAudit) bool {
	if e.At.IsZero() || e.At.Year() < 1 || e.At.Year() > 9999 || e.At != e.At.UTC() {
		return false
	}
	for _, value := range []string{e.Actor, e.Subject, e.RequestID} {
		if value == "" {
			continue
		}
		raw, err := hex.DecodeString(value)
		if len(raw) != 16 || err != nil || hex.EncodeToString(raw) != value {
			return false
		}
	}
	if e.Decision != "" {
		raw, err := hex.DecodeString(e.Decision)
		if len(raw) != 16 || err != nil || hex.EncodeToString(raw) != e.Decision {
			return false
		}
	}
	for _, value := range []string{e.Action, e.Outcome, e.Reason} {
		if len(value) == 0 || len(value) > 64 {
			return false
		}
		for _, c := range value {
			if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '.' || c == '_' || c == '/' || c == '-') {
				return false
			}
		}
	}
	for _, r := range e.Release {
		if r == (AuditRelease{}) {
			continue
		}
		if e.Action != "release.activate" || e.Outcome != "allow" || r.Ordinal < 1 || r.RoleVersion < 1 ||
			(r.Channel != Stable && r.Channel != Beta && r.Channel != Dev) || !releaseCommit.MatchString(r.SourceCommit) {
			return false
		}
		for _, digest := range []string{r.TargetSHA256, r.AssignmentSHA256, r.EvidenceSHA256, r.RoleSHA256} {
			if !releaseSHA.MatchString(digest) {
				return false
			}
		}
	}
	return e.Outcome == "allow" || e.Outcome == "deny" || e.Outcome == "observe"
}

func (a *MemoryAudit) append(e AuditEvent) {
	r := auditRecord(a.image.Head, e)
	a.image.Records = append(a.image.Records, r)
	a.image.Head = AuditAnchor{Sequence: a.image.Head.Sequence + 1, EventID: e.ID, Digest: r.Hash}
}

func (a *MemoryAudit) Commit(ctx context.Context, records []DiscordAudit, apply func()) error {
	a.mu.Lock()
	preserve := ctx.Err() != nil || a.down || a.pending || a.closed.Load() || len(records) > a.limit-len(a.image.Records)
	if !preserve {
		for _, event := range records {
			event.At = event.At.UTC()
			if !validAuditEvent(event) {
				preserve = true
				break
			}
		}
	}
	if preserve {
		// Reserve denial IDs under the audit lock, then release it before the
		// journal append so journal I/O has a single bounded owner and audit
		// reads never block on it.
		denials, fenced := a.reserveDenialsLocked(records)
		a.mu.Unlock()
		_ = a.persistDenials(denials)
		_ = fenced
		return ErrUnavailable
	}
	for _, event := range records {
		a.image.LastEventID++
		event.At = event.At.UTC()
		a.append(AuditEvent{a.image.LastEventID, event})
	}
	apply()
	a.mu.Unlock()
	return nil
}

func (a *MemoryAudit) PreserveDenials(events []DiscordAudit) error {
	a.mu.Lock()
	denials, fenced := a.reserveDenialsLocked(events)
	a.mu.Unlock()
	if err := a.persistDenials(denials); err != nil {
		return err
	}
	if fenced {
		return ErrUnavailable
	}
	return nil
}

// reserveDenialsLocked marks the audit pending and assigns monotonic denial IDs
// under the audit lock. An invalid denial cannot be journaled and fences
// admission immediately. It returns the valid denials to persist and whether an
// invalid event fenced admission.
func (a *MemoryAudit) reserveDenialsLocked(events []DiscordAudit) ([]AuditEvent, bool) {
	var denials []AuditEvent
	fenced := false
	for _, event := range events {
		if event.Outcome != "deny" {
			continue
		}
		a.pending = true
		a.image.LastEventID++
		event.At = event.At.UTC()
		if !validAuditEvent(event) {
			a.closed.Store(true)
			a.journalFailures.Add(1)
			fenced = true
			continue
		}
		denials = append(denials, AuditEvent{a.image.LastEventID, event})
	}
	return denials, fenced
}

// persistDenials appends denial events to the journal without holding the audit
// lock. A nil journal or an append failure fences admission.
func (a *MemoryAudit) persistDenials(denials []AuditEvent) error {
	var err error
	for _, event := range denials {
		if a.journal == nil || a.journal.Append(event) != nil {
			a.closed.Store(true)
			a.journalFailures.Add(1)
			err = ErrUnavailable
		}
	}
	return err
}

func (a *MemoryAudit) Image() AuditImage {
	a.mu.Lock()
	defer a.mu.Unlock()
	out := a.image
	out.Records = slices.Clone(out.Records)
	return out
}

func verifyAuditImage(image AuditImage, trusted AuditCheckpoint) bool {
	prefix, head := trusted.Prefix, trusted.Head
	if image.Checkpoint() != trusted || prefix.Sequence > head.Sequence ||
		head.Sequence-prefix.Sequence != uint64(len(image.Records)) ||
		(prefix.Sequence == 0) != (prefix.Digest == [32]byte{}) ||
		(prefix.Sequence == 0) != (prefix.EventID == 0) || head.EventID > image.LastEventID {
		return false
	}
	cursor := prefix
	for _, record := range image.Records {
		if record.ID <= cursor.EventID || record.ID > image.LastEventID ||
			!validAuditEvent(record.DiscordAudit) || auditRecord(cursor, record.AuditEvent) != record {
			return false
		}
		cursor = AuditAnchor{cursor.Sequence + 1, record.ID, record.Hash}
	}
	return cursor == head
}

// Prune removes a contiguous old prefix covered by an independently persisted
// checkpoint. Equality at 90 days is eligible; shorter retention fails closed.
func (a *MemoryAudit) Prune(now time.Time, retention time.Duration, checkpoint AuditAnchor) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	n := checkpoint.Sequence - a.image.Prefix.Sequence
	if retention < AuditRetention || checkpoint.Sequence < a.image.Prefix.Sequence ||
		n > uint64(len(a.image.Records)) || a.closed.Load() || a.pending || !verifyAuditImage(a.image, a.image.Checkpoint()) {
		return ErrUnavailable
	}
	if entries, err := a.journal.Entries(); err != nil || len(entries) != 0 {
		return ErrUnavailable
	}
	cursor := a.image.Prefix
	for _, r := range a.image.Records[:n] {
		if r.At.After(now.Add(-retention)) {
			return ErrUnavailable
		}
		cursor = AuditAnchor{cursor.Sequence + 1, r.ID, r.Hash}
	}
	if cursor != checkpoint {
		return ErrUnavailable
	}
	a.image.Records = slices.Clone(a.image.Records[n:])
	a.image.Prefix = checkpoint
	return nil
}

// Restore verifies independent anchors, then merges all retained journal entries
// idempotently. A failed verification leaves mandatory admission fenced.
func (a *MemoryAudit) Restore(image AuditImage, trusted AuditCheckpoint) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.closed.Store(true)
	if a.down || len(image.Records) > a.limit || !verifyAuditImage(image, trusted) || a.journal == nil {
		return ErrUnavailable
	}
	entries, err := a.journal.Entries()
	if err != nil {
		return ErrUnavailable
	}
	seen := make(map[uint64]DiscordAudit, len(image.Records))
	for _, r := range image.Records {
		seen[r.ID] = r.DiscordAudit
	}
	var pending []AuditEvent
	last := image.Head.EventID
	for _, e := range entries {
		if e.ID == 0 || !validAuditEvent(e.DiscordAudit) || e.Outcome != "deny" {
			return ErrUnavailable
		}
		if prior, ok := seen[e.ID]; ok {
			if prior != e.DiscordAudit {
				return ErrUnavailable
			}
			continue
		}
		if e.ID <= last {
			return ErrUnavailable
		}
		last = e.ID
		pending = append(pending, e)
		seen[e.ID] = e.DiscordAudit
	}
	if len(pending) > a.limit-len(image.Records) {
		return ErrUnavailable
	}
	image.Records = slices.Clone(image.Records)
	image.LastEventID = max(image.LastEventID, a.image.LastEventID)
	a.image = image
	for _, e := range pending {
		a.append(e)
		a.image.LastEventID = max(a.image.LastEventID, e.ID)
	}
	a.pending = false
	a.closed.Store(false)
	return nil
}

// RetireJournal frees journal capacity only after the exact reconciled image
// has been checkpointed independently. Restore remains safe if interrupted
// before retirement because every journal record still matches the image.
func (a *MemoryAudit) RetireJournal(trusted AuditCheckpoint) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.down || a.pending || a.closed.Load() || !verifyAuditImage(a.image, trusted) {
		return ErrUnavailable
	}
	entries, err := a.journal.Entries()
	if err != nil {
		return err
	}
	seen := make(map[uint64]DiscordAudit, len(a.image.Records))
	for _, r := range a.image.Records {
		seen[r.ID] = r.DiscordAudit
	}
	for _, e := range entries {
		if seen[e.ID] != e.DiscordAudit {
			return ErrUnavailable
		}
	}
	if err := a.journal.Retire(entries); err != nil {
		a.closed.Store(true)
		a.journalFailures.Add(1)
		return err
	}
	return nil
}

// MemoryDenialJournal provides deterministic bounded outage coverage in QA.
type MemoryDenialJournal struct {
	mu      sync.Mutex
	limit   int
	entries []AuditEvent
}

func NewMemoryDenialJournal(limit int) *MemoryDenialJournal {
	return &MemoryDenialJournal{limit: limit}
}

func (j *MemoryDenialJournal) Append(e AuditEvent) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	for _, prior := range j.entries {
		if prior.ID == e.ID {
			if prior != e {
				return ErrUnavailable
			}
			return nil
		}
	}
	if len(j.entries) >= j.limit {
		return ErrUnavailable
	}
	j.entries = append(j.entries, e)
	return nil
}

func (j *MemoryDenialJournal) Entries() ([]AuditEvent, error) {
	j.mu.Lock()
	defer j.mu.Unlock()
	return slices.Clone(j.entries), nil
}

func (j *MemoryDenialJournal) Retire(expected []AuditEvent) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	if !slices.Equal(j.entries, expected) {
		return ErrUnavailable
	}
	j.entries = nil
	return nil
}
