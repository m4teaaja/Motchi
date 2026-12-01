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
	Commit(context.Context, []DiscordAudit, func(), func()) error
	PreserveDenials([]DiscordAudit) error
	PreserveDenialsContext(context.Context, []DiscordAudit) error
	AdmissionClosed() bool
}

// DenialJournal is independent of the primary transaction. Append must be
// durable before returning and idempotent by ID and exact event.
type DenialJournal interface {
	Append(AuditEvent) error
	Entries() ([]AuditEvent, error)
	// Reads and retirement must honor cancellation even after acquiring ownership.
	EntriesContext(context.Context) ([]AuditEvent, error)
	// RetireContext resets only the exact reconciled journal after an external
	// checkpoint. Pending I/O must retain exclusive ownership after cancellation.
	RetireContext(context.Context, []AuditEvent) error
}

func newJournalGate() chan struct{} {
	gate := make(chan struct{}, 1)
	gate <- struct{}{}
	return gate
}

func takeJournalGate(ctx context.Context, gate chan struct{}) bool {
	select {
	case <-ctx.Done():
		return false
	case <-gate:
		if ctx.Err() != nil {
			gate <- struct{}{}
			return false
		}
		return true
	}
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
type denialAppend struct {
	event AuditEvent
	ack   chan error
	seq   uint64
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
	mu                sync.Mutex
	restoreGate       chan struct{}
	journal           DenialJournal
	limit             int
	down, pending     bool
	closed            atomic.Bool
	journalFailures   atomic.Uint64
	journalReserved   uint64
	journalAcked      atomic.Uint64
	afterRestoreFlush func() // nil outside deterministic in-package race tests
	image             AuditImage

	// denials is the bounded, FIFO queue into the single journal writer. The
	// writer owns every journal append so reserved denial IDs reach disk in ID
	// order and a slow journal sync never blocks the repository owner.
	denials chan denialAppend
	// flush carries drain-acknowledgement requests to the writer. The writer
	// drains queued denials before acknowledging, so a restore cannot reopen
	// admission before an in-flight denial lands.
	flush chan chan struct{}
}

// denialQueueCap bounds the pending journal writes a single audit may queue
// before it fails closed rather than blocking its caller.
const denialQueueCap = 64

func NewMemoryAudit(limit int, journal DenialJournal) *MemoryAudit {
	a := &MemoryAudit{limit: limit, journal: journal, restoreGate: make(chan struct{}, 1)}
	a.restoreGate <- struct{}{}
	if journal == nil {
		a.pending = true
	} else {
		a.denials = make(chan denialAppend, denialQueueCap)
		a.flush = make(chan chan struct{}, 1)
		go a.runWriter()
		ctx, cancel := context.WithTimeout(context.Background(), journalOperationTimeout)
		events, err := journal.EntriesContext(ctx)
		cancel()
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

// runWriter is the single ordered journal writer. It appends queued denials in
// reservation order, fences admission on an append failure, and acknowledges
// flush requests only after draining the queue.
func (a *MemoryAudit) runWriter() {
	for {
		select {
		case request := <-a.denials:
			err := a.journal.Append(request.event)
			if err != nil {
				a.closed.Store(true)
				a.journalFailures.Add(1)
			} else {
				a.journalAcked.Store(request.seq)
			}
			request.ack <- err
		case ack := <-a.flush:
			a.drain()
			close(ack)
		}
	}
}

// drain appends every currently queued denial. A caller holding the audit lock
// prevents new enqueues, so the queue is stable while it runs.
func (a *MemoryAudit) drain() {
	for {
		select {
		case request := <-a.denials:
			err := a.journal.Append(request.event)
			if err != nil {
				a.closed.Store(true)
				a.journalFailures.Add(1)
			} else {
				a.journalAcked.Store(request.seq)
			}
			request.ack <- err
		default:
			return
		}
	}
}

// Flush waits for all previously queued denials to be durably appended. It is
// the restore/reopen barrier: callers must flush before reading the journal or
// closing the underlying store.
func (a *MemoryAudit) Flush() {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	_ = a.FlushContext(ctx)
}

// FlushContext waits for the ordered writer without holding the audit-state
// mutex. A stalled fsync therefore cannot block unrelated repository callers.
func (a *MemoryAudit) FlushContext(ctx context.Context) error {
	if a.journal == nil {
		return ErrUnavailable
	}
	ack := make(chan struct{})
	select {
	case a.flush <- ack:
	case <-ctx.Done():
		return ErrUnavailable
	}
	select {
	case <-ack:
		if a.journalFailures.Load() != 0 {
			return ErrUnavailable
		}
		return nil
	case <-ctx.Done():
		return ErrUnavailable
	}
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

// legacyAuditEventEncoding is the exact serialization the parent journal format
// used for an audit event: the Decision field was always present (empty when
// absent) before it gained omitempty. Field order and that always-present field
// are part of the stored hash, so a parent-format frame must be verified with
// this same encoding.
type legacyAuditEventEncoding struct {
	ID                        uint64
	At                        time.Time
	RequestID, Actor, Subject string
	Action, Outcome, Reason   string
	Release                   [3]AuditRelease
	Decision                  string
}

// legacyAuditRecordEncoding extends the legacy event encoding with the two
// hash-linked anchor fields, matching the parent's flat AuditRecord frame.
type legacyAuditRecordEncoding struct {
	legacyAuditEventEncoding
	Previous, Hash [32]byte
}

type preDecisionAuditEventEncoding struct {
	ID                        uint64
	At                        time.Time
	RequestID, Actor, Subject string
	Action, Outcome, Reason   string
	Release                   [3]AuditRelease
}

type preDecisionAuditRecordEncoding struct {
	preDecisionAuditEventEncoding
	Previous, Hash [32]byte
}

// legacyAuditRecord recomputes the hash-linked record for a parent-format frame
// using the pre-omitempty Decision encoding.
func legacyAuditRecord(anchor AuditAnchor, e AuditEvent) AuditRecord {
	raw, _ := json.Marshal(legacyAuditEventEncoding{ID: e.ID, At: e.At, RequestID: e.RequestID,
		Actor: e.Actor, Subject: e.Subject, Action: e.Action, Outcome: e.Outcome, Reason: e.Reason,
		Release: e.Release, Decision: e.Decision})
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(anchor.Digest[:])
	_, _ = h.Write(raw)
	var digest [32]byte
	copy(digest[:], h.Sum(nil))
	return AuditRecord{AuditEvent: e, Previous: anchor.Digest, Hash: digest}
}

func preDecisionAuditRecord(anchor AuditAnchor, e AuditEvent) AuditRecord {
	raw, _ := json.Marshal(preDecisionAuditEventEncoding{ID: e.ID, At: e.At, RequestID: e.RequestID,
		Actor: e.Actor, Subject: e.Subject, Action: e.Action, Outcome: e.Outcome, Reason: e.Reason,
		Release: e.Release})
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(anchor.Digest[:])
	_, _ = h.Write(raw)
	var digest [32]byte
	copy(digest[:], h.Sum(nil))
	return AuditRecord{AuditEvent: e, Previous: anchor.Digest, Hash: digest}
}

// marshalLegacyRecord reproduces the parent journal's canonical frame bytes for
// a flat AuditRecord frame, for the migration canonicalization check.
func marshalLegacyRecord(rec AuditRecord) ([]byte, error) {
	return json.Marshal(legacyAuditRecordEncoding{
		legacyAuditEventEncoding: legacyAuditEventEncoding{ID: rec.ID, At: rec.At, RequestID: rec.RequestID,
			Actor: rec.Actor, Subject: rec.Subject, Action: rec.Action, Outcome: rec.Outcome, Reason: rec.Reason,
			Release: rec.Release, Decision: rec.Decision},
		Previous: rec.Previous, Hash: rec.Hash,
	})
}

func marshalPreDecisionRecord(rec AuditRecord) ([]byte, error) {
	return json.Marshal(preDecisionAuditRecordEncoding{
		preDecisionAuditEventEncoding: preDecisionAuditEventEncoding{ID: rec.ID, At: rec.At, RequestID: rec.RequestID,
			Actor: rec.Actor, Subject: rec.Subject, Action: rec.Action, Outcome: rec.Outcome, Reason: rec.Reason,
			Release: rec.Release},
		Previous: rec.Previous, Hash: rec.Hash,
	})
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

func (a *MemoryAudit) Commit(ctx context.Context, records []DiscordAudit, apply, releaseSerialization func()) error {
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
		// Reserve denial IDs and enqueue them to the single ordered writer
		// under the audit lock, then release it. The writer appends in ID
		// order without blocking the repository owner on journal sync.
		acks, overflow := a.reserveDenialsLocked(records)
		a.mu.Unlock()
		if releaseSerialization != nil {
			releaseSerialization()
		}
		// Mandatory denial durability is acknowledged only after repository
		// serialization has been released. The queue's single writer owns order.
		_ = a.awaitDenials(ctx, acks, overflow)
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
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return a.PreserveDenialsContext(ctx, events)
}

func (a *MemoryAudit) PreserveDenialsContext(ctx context.Context, events []DiscordAudit) error {
	a.mu.Lock()
	acks, overflow := a.reserveDenialsLocked(events)
	a.mu.Unlock()
	if !a.awaitDenials(ctx, acks, overflow) {
		return ErrUnavailable
	}
	return nil
}

// reserveDenialsLocked marks the audit pending, assigns monotonic denial IDs and
// enqueues them to the single ordered writer, all under the audit lock. An
// invalid denial cannot be journaled and fences admission immediately. It
// returns whether an invalid event fenced admission.
func (a *MemoryAudit) reserveDenialsLocked(events []DiscordAudit) ([]chan error, bool) {
	var acks []chan error
	overflow := false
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
			overflow = true
			continue
		}
		ack, ok := a.enqueueLocked(AuditEvent{a.image.LastEventID, event})
		if !ok {
			overflow = true
		} else {
			acks = append(acks, ack)
		}
	}
	return acks, overflow
}

// enqueueLocked hands a denial to the ordered writer without blocking. A nil
// journal or a full queue fences admission instead of stalling the caller.
func (a *MemoryAudit) enqueueLocked(e AuditEvent) (chan error, bool) {
	if a.journal == nil {
		a.closed.Store(true)
		a.journalFailures.Add(1)
		return nil, false
	}
	ack := make(chan error, 1)
	a.journalReserved++
	seq := a.journalReserved
	select {
	case a.denials <- denialAppend{event: e, ack: ack, seq: seq}:
		return ack, true
	default:
		a.closed.Store(true)
		a.journalFailures.Add(1)
		return nil, false
	}
}

func (a *MemoryAudit) awaitDenials(ctx context.Context, acks []chan error, overflow bool) bool {
	ok := !overflow
	for _, ack := range acks {
		select {
		case err := <-ack:
			if err != nil {
				ok = false
			}
		case <-ctx.Done():
			ok = false
		}
	}
	return ok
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
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return a.PruneContext(ctx, now, retention, checkpoint)
}

func (a *MemoryAudit) PruneContext(ctx context.Context, now time.Time, retention time.Duration, checkpoint AuditAnchor) error {
	a.mu.Lock()
	n := checkpoint.Sequence - a.image.Prefix.Sequence
	if a.journal == nil || retention < AuditRetention || checkpoint.Sequence < a.image.Prefix.Sequence ||
		n > uint64(len(a.image.Records)) || a.closed.Load() || a.pending || !verifyAuditImage(a.image, a.image.Checkpoint()) {
		a.mu.Unlock()
		return ErrUnavailable
	}
	observed := a.image.Checkpoint()
	lastEventID := a.image.LastEventID
	a.mu.Unlock()
	if entries, err := a.journal.EntriesContext(ctx); err != nil || len(entries) != 0 {
		return ErrUnavailable
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.journal == nil || a.closed.Load() || a.pending || a.image.Checkpoint() != observed || a.image.LastEventID != lastEventID ||
		checkpoint.Sequence < a.image.Prefix.Sequence || checkpoint.Sequence-a.image.Prefix.Sequence > uint64(len(a.image.Records)) ||
		!verifyAuditImage(a.image, a.image.Checkpoint()) {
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
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return a.RestoreContext(ctx, image, trusted)
}

// RestoreContext is the cancellable restore/reconciliation barrier. It closes
// admission before waiting and never holds the audit mutex while the journal
// writer acknowledges its drain.
func (a *MemoryAudit) RestoreContext(ctx context.Context, image AuditImage, trusted AuditCheckpoint) error {
	select {
	case <-a.restoreGate:
		defer func() { a.restoreGate <- struct{}{} }()
	case <-ctx.Done():
		return ErrUnavailable
	}
	a.mu.Lock()
	a.closed.Store(true)
	invalid := a.down || len(image.Records) > a.limit || !verifyAuditImage(image, trusted) || a.journal == nil || a.journalFailures.Load() != 0
	a.mu.Unlock()
	if invalid {
		return ErrUnavailable
	}
	// Drain outside the audit lock, then acquire it only after observing an
	// empty queue. New reservations require the same lock, so the queue remains
	// empty until reconciliation has installed the restored state.
	for {
		if err := a.FlushContext(ctx); err != nil {
			return ErrUnavailable
		}
		if a.afterRestoreFlush != nil {
			a.afterRestoreFlush()
		}
		a.mu.Lock()
		if a.down || a.journalFailures.Load() != 0 {
			a.mu.Unlock()
			return ErrUnavailable
		}
		if len(a.denials) != 0 || a.journalAcked.Load() != a.journalReserved {
			a.mu.Unlock()
			continue
		}
		lastReserved := a.image.LastEventID
		a.mu.Unlock()
		entries, err := a.journal.EntriesContext(ctx)
		if err != nil {
			return ErrUnavailable
		}
		a.mu.Lock()
		if a.down || a.journalFailures.Load() != 0 {
			a.mu.Unlock()
			return ErrUnavailable
		}
		if len(a.denials) != 0 || a.image.LastEventID != lastReserved {
			a.mu.Unlock()
			continue
		}
		return a.reconcileLocked(image, entries)
	}
}

func (a *MemoryAudit) reconcileLocked(image AuditImage, entries []AuditEvent) error {
	defer a.mu.Unlock()
	if a.down || a.journalFailures.Load() != 0 {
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
	if a.journalFailures.Load() != 0 {
		return ErrUnavailable
	}
	a.closed.Store(false)
	return nil
}

// RetireJournal frees journal capacity only after the exact reconciled image
// has been checkpointed independently. Restore remains safe if interrupted
// before retirement because every journal record still matches the image.
func (a *MemoryAudit) RetireJournal(trusted AuditCheckpoint) error {
	select {
	case <-a.restoreGate:
		defer func() { a.restoreGate <- struct{}{} }()
	default:
		return ErrUnavailable
	}
	a.mu.Lock()
	if a.down || a.pending || a.closed.Load() || !verifyAuditImage(a.image, trusted) {
		a.mu.Unlock()
		return ErrUnavailable
	}
	a.closed.Store(true)
	a.mu.Unlock()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	if err := a.FlushContext(ctx); err != nil {
		return ErrUnavailable
	}
	a.mu.Lock()
	if a.down || a.pending || a.journalFailures.Load() != 0 || !verifyAuditImage(a.image, trusted) {
		a.mu.Unlock()
		return ErrUnavailable
	}
	image := a.image
	a.mu.Unlock()
	entries, err := a.journal.EntriesContext(ctx)
	if err != nil {
		return err
	}
	seen := make(map[uint64]DiscordAudit, len(image.Records))
	for _, r := range image.Records {
		seen[r.ID] = r.DiscordAudit
	}
	for _, e := range entries {
		if seen[e.ID] != e.DiscordAudit {
			return ErrUnavailable
		}
	}
	if err := a.journal.RetireContext(ctx, entries); err != nil {
		a.closed.Store(true)
		a.journalFailures.Add(1)
		return err
	}
	if err := a.FlushContext(ctx); err != nil {
		return ErrUnavailable
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.down || a.pending || a.journalFailures.Load() != 0 || a.image.LastEventID != image.LastEventID {
		return ErrUnavailable
	}
	a.closed.Store(false)
	return nil
}

// MemoryDenialJournal provides deterministic bounded outage coverage in QA.
type MemoryDenialJournal struct {
	gate    chan struct{}
	limit   int
	entries []AuditEvent
}

func NewMemoryDenialJournal(limit int) *MemoryDenialJournal {
	return &MemoryDenialJournal{limit: limit, gate: newJournalGate()}
}

func (j *MemoryDenialJournal) Append(e AuditEvent) error {
	<-j.gate
	defer func() { j.gate <- struct{}{} }()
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
	return j.EntriesContext(context.Background())
}

func (j *MemoryDenialJournal) EntriesContext(ctx context.Context) ([]AuditEvent, error) {
	if !takeJournalGate(ctx, j.gate) {
		return nil, ErrUnavailable
	}
	defer func() { j.gate <- struct{}{} }()
	return slices.Clone(j.entries), nil
}

func (j *MemoryDenialJournal) Retire(expected []AuditEvent) error {
	return j.RetireContext(context.Background(), expected)
}

func (j *MemoryDenialJournal) RetireContext(ctx context.Context, expected []AuditEvent) error {
	if !takeJournalGate(ctx, j.gate) {
		return ErrUnavailable
	}
	defer func() { j.gate <- struct{}{} }()
	if !slices.Equal(j.entries, expected) {
		return ErrUnavailable
	}
	j.entries = nil
	return nil
}
