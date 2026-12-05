package service

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/subtle"
	"database/sql"
	"database/sql/driver"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"slices"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"
)

const (
	v2IdentityLock int64 = 774118206
	v2AccessKind   int16 = 1
	v2RefreshKind  int16 = 2
	v2AuditLimit         = 1000
)

func requireExactlyOneRow(result sql.Result) error {
	affected, err := result.RowsAffected()
	if err != nil {
		return err
	}
	if affected != 1 {
		return fmt.Errorf("statement affected %d rows, want exactly one", affected)
	}
	return nil
}

// ProtectedCheckpoint is the monotonic state held outside the primary service
// database. Its store exposes only compare-and-swap operations to the service.
type ProtectedCheckpoint struct {
	Journal      JournalCheckpoint
	Audit        AuditCheckpoint
	AcceptedAt   time.Time
	InventoryPin string
}

type protectedCheckpointStore interface {
	JournalCheckpointStore
	LoadProtected(context.Context) (ProtectedCheckpoint, error)
	AdvanceProtected(context.Context, ProtectedCheckpoint, ProtectedCheckpoint) error
}

type persistedV2State struct {
	Version       uint8                 `json:"version"`
	GrantEpoch    string                `json:"grantEpoch"`
	GrantRevision uint64                `json:"grantRevision"`
	GrantMask     uint8                 `json:"grantMask"`
	Access        [v2SessionCap]V2Token `json:"access"`
	Refresh       V2Refresh             `json:"refresh"`
}

// PostgresV2Store implements the production V2 transaction boundary. One
// service process owns it; a PostgreSQL advisory lock also fences accidental
// second replicas and serializes the legacy identity mutation surface.
type PostgresV2Store struct {
	DB           *sql.DB
	checkpoint   protectedCheckpointStore
	journal      DenialJournal
	inventoryPin string

	mu        sync.RWMutex
	closed    atomic.Bool
	ready     atomic.Bool
	protected ProtectedCheckpoint
	codes     map[string]string // single-process, short-lived OAuth codes; never persisted
	// reservedAuditID is the highest event ID any preserved batch may occupy.
	reservedAuditID uint64
}

func NewPostgresV2Store(db *sql.DB, checkpoint protectedCheckpointStore, journal DenialJournal) (*PostgresV2Store, error) {
	if db == nil || checkpoint == nil || journal == nil {
		return nil, ErrInvalid
	}
	return &PostgresV2Store{DB: db, checkpoint: checkpoint, journal: journal, codes: make(map[string]string)}, nil
}

func (p *PostgresV2Store) durableV2Marker() {}

// V2Repository returns the package-sealed adapter consumed by NewDiscordV2.
// Callers cannot seal an arbitrary implementation, and this adapter remains
// unavailable until Initialize has reconciled the primary image, checkpoint,
// denial journal, and accepted-time floor.
func (p *PostgresV2Store) V2Repository() V2Repository {
	if p == nil || !p.Ready(context.Background()) {
		return nil
	}
	return newDurableV2Composition(p)
}

func (p *PostgresV2Store) Ready(context.Context) bool {
	return p != nil && p.ready.Load() && !p.closed.Load()
}

func (p *PostgresV2Store) AdmissionClosed() bool {
	return p == nil || !p.ready.Load() || p.closed.Load()
}

func (p *PostgresV2Store) failClosed() {
	p.closed.Store(true)
	p.ready.Store(false)
}

func (p *PostgresV2Store) discardDiscordCode(id string) {
	if p == nil || id == "" {
		return
	}
	p.mu.Lock()
	delete(p.codes, id)
	p.mu.Unlock()
}

func commitDiscordCodeCache(codes map[string]string, claim DiscordClaim) {
	if claim.Code == "" || claim.Phase == DiscordTerminal {
		delete(codes, claim.ID)
		return
	}
	codes[claim.ID] = claim.Code
}

// scanDeletedClaimIDs reads the claim_id values returned by a DELETE ... RETURNING
// statement and closes the result set, so the transaction may run its next statement.
func scanDeletedClaimIDs(rows *sql.Rows) ([]string, error) {
	var ids []string
	for rows.Next() {
		var id string
		if err := rows.Scan(&id); err != nil {
			_ = rows.Close()
			return nil, err
		}
		ids = append(ids, id)
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return nil, err
	}
	if err := rows.Close(); err != nil {
		return nil, err
	}
	return ids, nil
}

// evictDiscordCodes drops the cached codes of rows whose deletion has committed.
// The caller holds p.mu, which guards p.codes. The cache key is the row key, the
// same claim ID that commitDiscordCodeCache and UpdateDiscord use.
func evictDiscordCodes(codes map[string]string, ids []string) {
	for _, id := range ids {
		delete(codes, id)
	}
}

func discordClaimChanged(before, after DiscordClaim) bool {
	if before.Code != after.Code {
		return true
	}
	oldPayload, oldErr := encodeDiscordClaim(before)
	newPayload, newErr := encodeDiscordClaim(after)
	return oldErr != nil || newErr != nil || !bytes.Equal(oldPayload, newPayload)
}

// RequireInventoryPin binds this QA service instance to the exact export
// digest configured by its operator. The independent checkpoint makes the
// first accepted digest write-once across service restarts.
func (p *PostgresV2Store) RequireInventoryPin(pin string) error {
	if p == nil || len(pin) != 64 || !lowerHex(pin) || p.ready.Load() {
		return ErrInvalid
	}
	p.inventoryPin = pin
	return nil
}

func (p *PostgresV2Store) Migrate(ctx context.Context) error {
	if p == nil || p.DB == nil {
		return ErrUnavailable
	}
	return (&PostgresStore{DB: p.DB}).Migrate(ctx)
}

// Initialize opens and reconciles the SQL audit image, protected checkpoint,
// and denial journal. A mismatch leaves admission closed.
func (p *PostgresV2Store) Initialize(ctx context.Context) error {
	if p == nil || p.DB == nil || p.checkpoint == nil || p.journal == nil {
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	p.failClosed()
	// An earlier commit with an unknown outcome may have deleted or ended rows
	// whose codes are still cached. Reopening starts without them, like a restart.
	clear(p.codes)
	protected, err := p.checkpoint.LoadProtected(ctx)
	if err != nil {
		return fmt.Errorf("%w: protected checkpoint read failed", ErrUnavailable)
	}
	if p.inventoryPin != "" && protected.InventoryPin != "" && protected.InventoryPin != p.inventoryPin {
		return fmt.Errorf("%w: protected inventory pin mismatch", ErrUnavailable)
	}
	image, accepted, err := p.loadAuditImage(ctx)
	if err != nil || accepted.Before(protected.AcceptedAt) || image.Prefix != protected.Audit.Prefix {
		return fmt.Errorf("%w: primary audit image or accepted-time floor invalid", ErrUnavailable)
	}
	if image.Head.Sequence < protected.Audit.Head.Sequence || image.LastEventID < protected.Audit.Head.EventID ||
		!verifyAuditSuffix(image, protected.Audit) {
		return fmt.Errorf("%w: primary audit image is behind or conflicts with checkpoint", ErrUnavailable)
	}
	entries, err := p.journal.EntriesContext(ctx)
	if err != nil || !journalCompatible(image, entries) {
		return fmt.Errorf("%w: independent denial journal conflicts with primary audit", ErrUnavailable)
	}
	if image.Checkpoint() != protected.Audit || accepted.After(protected.AcceptedAt) {
		next := protected
		next.Audit = image.Checkpoint()
		next.AcceptedAt = accepted
		if next.Audit.LastEventID < protected.Audit.LastEventID {
			next.Audit.LastEventID = protected.Audit.LastEventID
		}
		if err := p.checkpoint.AdvanceProtected(ctx, protected, next); err != nil {
			return fmt.Errorf("%w: failed to advance protected audit floor", ErrUnavailable)
		}
		protected = next
	}
	if len(entries) != 0 {
		image, protected, err = p.reconcileJournal(ctx, image, accepted, protected, entries)
		if err != nil {
			return fmt.Errorf("%w: denial journal reconciliation failed", ErrUnavailable)
		}
	}
	if err := p.DB.QueryRowContext(ctx, `UPDATE public.v2_service_state SET reconciled=true WHERE singleton RETURNING accepted_at`).Scan(&accepted); err != nil {
		return fmt.Errorf("%w: primary service state could not be marked reconciled", ErrUnavailable)
	}
	if accepted.Before(protected.AcceptedAt) || image.Checkpoint() != protected.Audit {
		return fmt.Errorf("%w: startup reconciliation did not match protected checkpoint", ErrUnavailable)
	}
	p.protected = protected
	p.closed.Store(false)
	p.ready.Store(true)
	return nil
}

// AcceptInventoryPin is called only after the configured export has passed
// signed activation. A populated independent pin is immutable.
func (p *PostgresV2Store) AcceptInventoryPin(ctx context.Context) error {
	if p == nil || p.inventoryPin == "" || !p.Ready(ctx) {
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.protected.InventoryPin == p.inventoryPin {
		return nil
	}
	if p.protected.InventoryPin != "" {
		p.failClosed()
		return ErrUnavailable
	}
	next := p.protected
	next.InventoryPin = p.inventoryPin
	if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
		p.failClosed()
		return ErrUnavailable
	}
	p.protected = next
	return nil
}

func verifyAuditSuffix(image AuditImage, trusted AuditCheckpoint) bool {
	if image.Prefix != trusted.Prefix || trusted.Head.Sequence < trusted.Prefix.Sequence || image.Head.Sequence < trusted.Head.Sequence ||
		len(image.Records) != int(image.Head.Sequence-image.Prefix.Sequence) || image.LastEventID < trusted.LastEventID {
		return false
	}
	cursor := image.Prefix
	for _, record := range image.Records {
		if record.ID <= cursor.EventID || record.ID > image.LastEventID || !validAuditEvent(record.DiscordAudit) || auditRecord(cursor, record.AuditEvent) != record {
			return false
		}
		cursor = AuditAnchor{Sequence: cursor.Sequence + 1, EventID: record.ID, Digest: record.Hash}
		if cursor.Sequence == trusted.Head.Sequence && cursor != trusted.Head {
			return false
		}
	}
	return cursor == image.Head && trusted.Head.Sequence <= image.Head.Sequence
}

func journalCompatible(image AuditImage, entries []AuditEvent) bool {
	byID := make(map[uint64]DiscordAudit, len(image.Records))
	for _, record := range image.Records {
		byID[record.ID] = record.DiscordAudit
	}
	last := image.Head.EventID
	for _, event := range entries {
		if event.ID == 0 || !validAuditEvent(event.DiscordAudit) || event.Outcome != "deny" {
			return false
		}
		if prior, ok := byID[event.ID]; ok {
			if prior != event.DiscordAudit {
				return false
			}
			continue
		}
		if event.ID <= last {
			return false
		}
		last = event.ID
	}
	return true
}

func (p *PostgresV2Store) reconcileJournal(ctx context.Context, image AuditImage, accepted time.Time, protected ProtectedCheckpoint, entries []AuditEvent) (AuditImage, ProtectedCheckpoint, error) {
	var pending []AuditEvent
	byID := make(map[uint64]DiscordAudit, len(image.Records))
	for _, record := range image.Records {
		byID[record.ID] = record.DiscordAudit
	}
	for _, event := range entries {
		if prior, ok := byID[event.ID]; ok {
			if prior != event.DiscordAudit {
				return image, protected, ErrUnavailable
			}
			continue
		}
		pending = append(pending, event)
	}
	if len(pending) != 0 {
		tx, err := p.DB.BeginTx(ctx, nil)
		if err != nil {
			return image, protected, err
		}
		defer tx.Rollback()
		if err = lockV2(tx, ctx); err != nil {
			return image, protected, err
		}
		var sequence, eventID int64
		var digest []byte
		if err = tx.QueryRowContext(ctx, `SELECT sequence,event_id,event_hash FROM public.v2_audit_checkpoint WHERE singleton FOR UPDATE`).Scan(&sequence, &eventID, &digest); err != nil {
			return image, protected, err
		}
		anchor := AuditAnchor{Sequence: uint64(sequence), EventID: uint64(eventID)}
		copy(anchor.Digest[:], digest)
		for _, event := range pending {
			if event.ID <= anchor.EventID {
				return image, protected, ErrUnavailable
			}
			record := auditRecord(anchor, event)
			body, marshalErr := json.Marshal(event)
			if marshalErr != nil {
				return image, protected, ErrUnavailable
			}
			res, execErr := tx.ExecContext(ctx, `INSERT INTO public.v2_audit_events(sequence,event_id,event_body,previous_hash,event_hash,created_at) VALUES($1,$2,$3,$4,$5,$6)`,
				anchor.Sequence+1, event.ID, body, record.Previous[:], record.Hash[:], event.At.UTC().Truncate(time.Microsecond))
			if execErr != nil {
				return image, protected, execErr
			} else if err := requireExactlyOneRow(res); err != nil {
				return image, protected, err
			}
			anchor = AuditAnchor{Sequence: anchor.Sequence + 1, EventID: event.ID, Digest: record.Hash}
		}
		res, execErr := tx.ExecContext(ctx, `UPDATE public.v2_audit_checkpoint SET sequence=$1,event_id=$2,event_hash=$3 WHERE singleton`, anchor.Sequence, anchor.EventID, anchor.Digest[:])
		if execErr != nil {
			return image, protected, execErr
		} else if err := requireExactlyOneRow(res); err != nil {
			return image, protected, err
		}
		if err = tx.Commit(); err != nil {
			return image, protected, err
		}
	}
	image, accepted, err := p.loadAuditImage(ctx)
	if err != nil {
		return image, protected, err
	}
	next := protected
	next.Audit = image.Checkpoint()
	if next.Audit.LastEventID < protected.Audit.LastEventID {
		next.Audit.LastEventID = protected.Audit.LastEventID
	}
	if accepted.After(next.AcceptedAt) {
		next.AcceptedAt = accepted
	}
	if err = p.checkpoint.AdvanceProtected(ctx, protected, next); err != nil {
		return image, protected, err
	}
	if err = p.journal.RetireContext(ctx, entries); err != nil {
		return image, protected, err
	}
	protected, err = p.checkpoint.LoadProtected(ctx)
	if err != nil || protected.Audit != next.Audit || protected.AcceptedAt.Before(next.AcceptedAt) {
		return image, next, ErrUnavailable
	}
	return image, protected, nil
}

func (p *PostgresV2Store) loadAuditImage(ctx context.Context) (AuditImage, time.Time, error) {
	tx, err := p.DB.BeginTx(ctx, &sql.TxOptions{Isolation: sql.LevelRepeatableRead, ReadOnly: true})
	if err != nil {
		return AuditImage{}, time.Time{}, err
	}
	defer tx.Rollback()
	var prefixSeq, prefixID, headSeq, headID int64
	var prefixDigest, headDigest []byte
	if err := tx.QueryRowContext(ctx, `SELECT prefix_sequence,prefix_event_id,prefix_hash,sequence,event_id,event_hash FROM public.v2_audit_checkpoint WHERE singleton`).Scan(&prefixSeq, &prefixID, &prefixDigest, &headSeq, &headID, &headDigest); err != nil {
		return AuditImage{}, time.Time{}, err
	}
	if prefixSeq < 0 || prefixID < prefixSeq || headSeq < prefixSeq || headID < prefixID || len(prefixDigest) != 32 || len(headDigest) != 32 || headSeq == prefixSeq && (headID != prefixID || !bytes.Equal(headDigest, prefixDigest)) {
		return AuditImage{}, time.Time{}, ErrUnavailable
	}
	image := AuditImage{Prefix: AuditAnchor{Sequence: uint64(prefixSeq), EventID: uint64(prefixID)}}
	copy(image.Prefix.Digest[:], prefixDigest)
	image.Head = image.Prefix
	rows, err := tx.QueryContext(ctx, `SELECT sequence,event_id,event_body,previous_hash,event_hash FROM public.v2_audit_events WHERE sequence>$1 ORDER BY sequence`, prefixSeq)
	if err != nil {
		return AuditImage{}, time.Time{}, err
	}
	for rows.Next() {
		var rowSeq, rowID int64
		var body, previous, hash []byte
		if err := rows.Scan(&rowSeq, &rowID, &body, &previous, &hash); err != nil {
			_ = rows.Close()
			return AuditImage{}, time.Time{}, err
		}
		if rowSeq < 1 || rowID < 1 || len(previous) != 32 || len(hash) != 32 {
			_ = rows.Close()
			return AuditImage{}, time.Time{}, ErrUnavailable
		}
		var event AuditEvent
		if err := json.Unmarshal(body, &event); err != nil || event.ID != uint64(rowID) {
			_ = rows.Close()
			return AuditImage{}, time.Time{}, ErrUnavailable
		}
		record := AuditRecord{AuditEvent: event}
		copy(record.Previous[:], previous)
		copy(record.Hash[:], hash)
		if uint64(rowSeq) != image.Head.Sequence+1 || record.Previous != image.Head.Digest || auditRecord(image.Head, event) != record || event.ID <= image.Head.EventID {
			_ = rows.Close()
			return AuditImage{}, time.Time{}, ErrUnavailable
		}
		image.Records = append(image.Records, record)
		image.Head = AuditAnchor{Sequence: uint64(rowSeq), EventID: uint64(rowID), Digest: record.Hash}
		image.LastEventID = event.ID
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return AuditImage{}, time.Time{}, err
	}
	if err := rows.Close(); err != nil {
		return AuditImage{}, time.Time{}, err
	}
	if image.LastEventID < image.Prefix.EventID {
		image.LastEventID = image.Prefix.EventID
	}
	var storedHeadDigest [32]byte
	copy(storedHeadDigest[:], headDigest)
	if image.Head.Sequence != uint64(headSeq) || image.Head.EventID != uint64(headID) || image.Head.Digest != storedHeadDigest {
		return AuditImage{}, time.Time{}, ErrUnavailable
	}
	var accepted time.Time
	if err := tx.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&accepted); err != nil {
		return AuditImage{}, time.Time{}, err
	}
	return image, accepted.UTC(), tx.Commit()
}

// guardV2Call runs caller code inside a V2 or Discord transaction. A panic or
// Goexit rolls back, preserves staged denials, closes admission and continues
// unwinding with its original value. An error return passes through unchanged.
// The staged denials are read when the unwind starts, so records staged before
// the failure are preserved.
func (p *PostgresV2Store) guardV2Call(ctx context.Context, tx *sql.Tx, work *postgresV2Tx, call func() error) error {
	returned := false
	defer func() {
		if returned {
			return
		}
		_ = tx.Rollback()
		p.failClosed()
		func() {
			defer func() { _ = recover() }()
			_ = p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		}()
		p.failClosed()
	}()
	err := call()
	returned = true
	return err
}

func (p *PostgresV2Store) UpdateV2(ctx context.Context, visit func(V2Transaction) error) error {
	if p == nil || visit == nil || p.AdmissionClosed() || ctx.Err() != nil {
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.AdmissionClosed() {
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		return ErrV2NotCommitted
	}
	defer tx.Rollback()
	if err = lockV2(tx, ctx); err != nil {
		return ErrV2NotCommitted
	}
	state, err := loadV2ServiceState(ctx, tx, true)
	if err != nil || !state.reconciled || state.accepted.Before(p.protected.AcceptedAt) {
		p.failClosed()
		return ErrUnavailable
	}
	work := newPostgresV2Tx(ctx, p, tx, state.accepted)
	callbackErr := p.guardV2Call(ctx, tx, work, func() error { return visit(work) })
	if callbackErr == nil {
		callbackErr = ctx.Err()
	}
	if callbackErr != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return fmt.Errorf("%w: %w", ErrV2NotCommitted, callbackErr)
	}
	if err := p.guardV2Call(ctx, tx, work, func() error {
		for _, before := range work.before {
			if err := before(); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return fmt.Errorf("%w: %w", ErrV2NotCommitted, err)
	}
	if work.hasAccountChanges() && len(work.audits) == 0 && !work.accepted.After(state.accepted) {
		_ = tx.Rollback()
		return ErrV2NotCommitted
	}
	if err := work.save(ctx); err != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return fmt.Errorf("%w: durable account write failed: %v", ErrV2NotCommitted, err)
	}
	next := p.protected
	if len(work.audits) != 0 {
		next.Audit, err = appendV2Audit(ctx, tx, p.protected.Audit, work.audits)
		if err != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return fmt.Errorf("%w: durable audit write failed: %v", ErrV2NotCommitted, err)
		}
	}
	if work.accepted.After(state.accepted) {
		res, execErr := tx.ExecContext(ctx, `UPDATE public.v2_service_state SET accepted_at=$1 WHERE singleton`, work.accepted)
		if execErr != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrV2NotCommitted
		} else if err := requireExactlyOneRow(res); err != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrV2NotCommitted
		}
		next.AcceptedAt = work.accepted
	}
	if err = tx.Commit(); err != nil {
		p.failClosed()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return ErrUnavailable
	}
	if next != p.protected {
		if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
			p.failClosed()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrUnavailable
		}
		p.protected = next
	}
	return nil
}

func (p *PostgresV2Store) GuardV2(ctx context.Context, digest [32]byte, visit func(*V2Account, time.Time) error) error {
	if p == nil || visit == nil || p.AdmissionClosed() || ctx.Err() != nil {
		return ErrUnavailable
	}
	p.mu.RLock()
	defer p.mu.RUnlock()
	conn, err := p.DB.Conn(ctx)
	if err != nil {
		return ErrUnavailable
	}
	defer conn.Close() // retain the dedicated session until its deferred unlock runs
	if _, err := conn.ExecContext(ctx, `SELECT pg_advisory_lock_shared($1)`, v2IdentityLock); err != nil {
		// PostgreSQL may have granted the session lock before the driver reports
		// cancellation or a transport error. Discard this session rather than
		// returning a possibly locked connection to the pool.
		_ = conn.Raw(func(any) error { return driver.ErrBadConn })
		return ErrUnavailable
	}
	// Conn.Close returns a healthy connection to database/sql's pool; it does
	// not release PostgreSQL session advisory locks. Register the bounded unlock
	// immediately so every later return and panic releases the shared fence.
	defer func() {
		unlockCtx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		var unlocked bool
		if err := conn.QueryRowContext(unlockCtx, `SELECT pg_advisory_unlock_shared($1)`, v2IdentityLock).Scan(&unlocked); err != nil || !unlocked {
			p.failClosed()
			_ = conn.Raw(func(any) error { return driver.ErrBadConn })
		}
	}()
	// Admission may close while this request waits to acquire the shared lock.
	// Recheck before any authorization reads so a request that crossed the
	// checkpoint fence cannot proceed using stale admission state.
	if p.AdmissionClosed() || ctx.Err() != nil {
		return ErrUnavailable
	}
	tx, err := conn.BeginTx(ctx, &sql.TxOptions{Isolation: sql.LevelRepeatableRead})
	if err != nil {
		return ErrUnavailable
	}
	defer tx.Rollback()
	state, err := loadV2ServiceState(ctx, tx, false)
	if err != nil || !state.reconciled || state.accepted.Before(p.protected.AcceptedAt) {
		_ = tx.Rollback()
		p.failClosed()
		return ErrUnavailable
	}
	work := newPostgresV2Tx(ctx, p, tx, state.accepted)
	work.readOnly = true
	account, err := work.Access(digest)
	if err != nil {
		_ = tx.Rollback()
		return ErrUnavailable
	}
	if err := tx.Commit(); err != nil {
		return ErrUnavailable
	}
	// The session advisory lock remains held, while the read transaction is
	// already committed. Unlock failure fences future requests but cannot change
	// a response that the callback may already have started.
	return visit(account, state.accepted)
}

func (p *PostgresV2Store) Commit(ctx context.Context, records []DiscordAudit, apply, releaseSerialization func()) error {
	if p == nil || p.AdmissionClosed() || ctx.Err() != nil || len(records) > v2AuditLimit {
		// Preserve staged denials before releasing serialization, so a
		// panicking release callback cannot drop them. The release is deferred
		// so a panicking preservation cannot keep serialization held.
		if releaseSerialization != nil {
			defer releaseSerialization()
		}
		if p != nil {
			p.failClosed()
			p.PreserveDenialsContext(ctx, records)
		}
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.AdmissionClosed() {
		if releaseSerialization != nil {
			defer releaseSerialization()
		}
		p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		p.failClosed()
		p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
		if releaseSerialization != nil {
			releaseSerialization()
		}
		return ErrUnavailable
	}
	defer tx.Rollback()
	if err = lockV2(tx, ctx); err != nil {
		p.failClosed()
		p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
		if releaseSerialization != nil {
			releaseSerialization()
		}
		return ErrUnavailable
	}
	next := p.protected
	if len(records) != 0 {
		next.Audit, err = appendV2Audit(ctx, tx, p.protected.Audit, records)
		if err != nil {
			p.failClosed()
			p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
			if releaseSerialization != nil {
				releaseSerialization()
			}
			return ErrUnavailable
		}
	}
	if err := tx.Commit(); err != nil {
		p.failClosed()
		p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
		if releaseSerialization != nil {
			releaseSerialization()
		}
		return ErrUnavailable
	}
	if next != p.protected {
		if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
			p.failClosed()
			p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
			if releaseSerialization != nil {
				releaseSerialization()
			}
			return ErrUnavailable
		}
		p.protected = next
	}
	if apply != nil {
		apply()
	}
	return nil
}

func (p *PostgresV2Store) PreserveDenials(records []DiscordAudit) error {
	ctx, cancel := context.WithTimeout(context.Background(), journalOperationTimeout)
	defer cancel()
	return p.PreserveDenialsContext(ctx, records)
}

func (p *PostgresV2Store) PreserveDenialsContext(ctx context.Context, records []DiscordAudit) error {
	if p == nil {
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.preserveDenialsLocked(ctx, records, p.protected.Audit.LastEventID)
}

// preserveDenialsLocked journals staged denials during a primary outage. The
// failed batch may already have committed in primary, so every position it holds
// (allowed records included) is reserved before anything can fail: later IDs
// start above the protected checkpoint, every reservation and every journaled
// entry. Each call is its own batch; equal payloads are separate events.
// The caller holds p.mu.
func (p *PostgresV2Store) preserveDenialsLocked(ctx context.Context, records []DiscordAudit, last uint64) error {
	last = max(last, p.reservedAuditID)
	count := uint64(len(records))
	if count > math.MaxUint64-last {
		p.failClosed()
		return ErrUnavailable
	}
	p.reservedAuditID = last + count
	if slices.ContainsFunc(records, func(record DiscordAudit) bool { return record.Outcome == "deny" }) {
		// The caller may already be canceled (Commit's early-return path). The
		// read is bounded on its own, so cancellation cannot drop a denial.
		readCtx, cancel := context.WithTimeout(context.WithoutCancel(ctx), journalOperationTimeout)
		entries, err := p.journal.EntriesContext(readCtx)
		cancel()
		if err != nil {
			p.failClosed()
			return ErrUnavailable
		}
		for _, entry := range entries {
			last = max(last, entry.ID)
		}
		if count > math.MaxUint64-last {
			p.failClosed()
			return ErrUnavailable
		}
		p.reservedAuditID = last + count
	}
	var first error
	for _, record := range records {
		last++
		if record.Outcome != "deny" {
			continue
		}
		record.At = record.At.UTC().Truncate(time.Microsecond)
		if !validAuditEvent(record) {
			first = ErrUnavailable
			break
		}
		if err := p.journal.Append(AuditEvent{ID: last, DiscordAudit: record}); err != nil {
			first = ErrUnavailable
			break
		}
	}
	p.failClosed()
	return first
}
func (p *PostgresV2Store) Close(ctx context.Context) error {
	if p == nil {
		return nil
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	p.failClosed()
	if p.journal == nil {
		return ErrUnavailable
	}
	if entries, err := p.journal.EntriesContext(ctx); err != nil || len(entries) != 0 {
		return ErrUnavailable
	}
	if closer, ok := p.journal.(interface{ Close() error }); ok {
		return closer.Close()
	}
	return nil
}

func lockV2(tx interface {
	QueryRowContext(context.Context, string, ...any) *sql.Row
}, ctx context.Context) error {
	var locked string
	return tx.QueryRowContext(ctx, `SELECT pg_advisory_xact_lock($1)::text`, v2IdentityLock).Scan(&locked)
}

type postgresV2ServiceState struct {
	accepted   time.Time
	reconciled bool
}

func loadV2ServiceState(ctx context.Context, tx interface {
	QueryRowContext(context.Context, string, ...any) *sql.Row
}, lock bool) (postgresV2ServiceState, error) {
	var state postgresV2ServiceState
	query := `SELECT accepted_at,reconciled FROM public.v2_service_state WHERE singleton`
	if lock {
		query += ` FOR UPDATE`
	}
	err := tx.QueryRowContext(ctx, query).Scan(&state.accepted, &state.reconciled)
	state.accepted = state.accepted.UTC()
	return state, err
}

type postgresV2Tx struct {
	ctx      context.Context
	owner    *PostgresV2Store
	tx       *sql.Tx
	accepted time.Time
	accounts map[string]*V2Account
	original map[string]*V2Account
	dirty    map[string]bool
	before   []func() error
	audits   []DiscordAudit
	readOnly bool
}

func newPostgresV2Tx(ctx context.Context, owner *PostgresV2Store, tx *sql.Tx, accepted time.Time) *postgresV2Tx {
	return &postgresV2Tx{ctx: ctx, owner: owner, tx: tx, accepted: accepted.UTC(),
		accounts: make(map[string]*V2Account), original: make(map[string]*V2Account), dirty: make(map[string]bool)}
}

func (t *postgresV2Tx) Access(digest [32]byte) (*V2Account, error) {
	return t.byToken(digest, v2AccessKind)
}
func (t *postgresV2Tx) Predecessor(digest [32]byte) (*V2Account, error) {
	return t.byToken(digest, v2RefreshKind)
}

func (t *postgresV2Tx) byToken(digest [32]byte, kind int16) (*V2Account, error) {
	var accountID string
	err := t.tx.QueryRowContext(t.ctx, `SELECT account_id FROM public.v2_tokens WHERE token_digest=$1 AND kind=$2`, digest[:], kind).Scan(&accountID)
	if errors.Is(err, sql.ErrNoRows) {
		err = t.tx.QueryRowContext(t.ctx, `SELECT account_id FROM public.v2_token_tombstones WHERE token_digest=$1 AND kind=$2`, digest[:], kind).Scan(&accountID)
	}
	if errors.Is(err, sql.ErrNoRows) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	return t.Account(accountID, false)
}

func (t *postgresV2Tx) Account(discordID string, create bool) (*V2Account, error) {
	if err := t.ctx.Err(); err != nil {
		return nil, err
	}
	if a := t.accounts[discordID]; a != nil {
		return a, nil
	}
	if !validDiscordID(discordID) {
		return nil, ErrInvalid
	}
	if create {
		if _, err := t.tx.ExecContext(t.ctx, `INSERT INTO public.accounts(discord_id) VALUES($1) ON CONFLICT(discord_id) DO NOTHING`, discordID); err != nil {
			return nil, err
		}
	}
	var disabled bool
	var epoch, deviceEpoch int64
	accountQuery := `SELECT disabled,epoch,device_epoch FROM public.accounts WHERE discord_id=$1`
	stateQuery := `SELECT state FROM public.v2_accounts WHERE account_id=$1`
	deviceQuery := `SELECT device_id,account_id,public_key,COALESCE(hwid_signal,''),hwid_reset_pending,revoked,registered_at FROM public.devices WHERE account_id=$1`
	if !t.readOnly {
		accountQuery += ` FOR UPDATE`
		stateQuery += ` FOR UPDATE`
		deviceQuery += ` FOR UPDATE`
	}
	err := t.tx.QueryRowContext(t.ctx, accountQuery, discordID).Scan(&disabled, &epoch, &deviceEpoch)
	if errors.Is(err, sql.ErrNoRows) {
		return nil, nil
	}
	if err != nil || epoch < 1 || deviceEpoch < 1 {
		return nil, ErrUnavailable
	}
	a := &V2Account{DiscordID: discordID, Disabled: disabled, AccountEpoch: uint64(epoch), DeviceEpoch: uint64(deviceEpoch)}
	var raw []byte
	err = t.tx.QueryRowContext(t.ctx, stateQuery, discordID).Scan(&raw)
	created := false
	if errors.Is(err, sql.ErrNoRows) {
		created = true
	} else if err != nil {
		return nil, err
	} else {
		var state persistedV2State
		decoder := json.NewDecoder(bytes.NewReader(raw))
		decoder.DisallowUnknownFields()
		if !uniqueJSON(raw) || decoder.Decode(&state) != nil || decoder.Decode(new(any)) != io.EOF || state.Version != 1 || state.GrantMask&^uint8(31) != 0 {
			return nil, ErrUnavailable
		}
		a.GrantEpoch, a.GrantRevision, a.GrantMask = state.GrantEpoch, state.GrantRevision, state.GrantMask
		a.Access, a.Refresh = state.Access, state.Refresh
	}
	var d Device
	err = t.tx.QueryRowContext(t.ctx, deviceQuery, discordID).
		Scan(&d.ID, &d.AccountID, &d.PublicKey, &d.HWIDSignal, &d.HWIDResetPending, &d.Revoked, &d.RegisteredAt)
	if err != nil && !errors.Is(err, sql.ErrNoRows) {
		return nil, err
	}
	if err == nil {
		a.Device = d
	}
	if !validPersistedV2Account(a) {
		return nil, ErrUnavailable
	}
	if err := t.verifyTokenIndex(discordID, a); err != nil {
		return nil, err
	}
	t.accounts[discordID] = a
	t.original[discordID] = cloneV2Account(a)
	t.dirty[discordID] = created
	return a, nil
}

func validPersistedV2Account(account *V2Account) bool {
	if account == nil || account.AccountEpoch == 0 || account.DeviceEpoch == 0 || account.GrantMask&^uint8(31) != 0 {
		return false
	}
	if account.GrantRevision == 0 {
		if account.GrantEpoch != "" || account.GrantMask != 0 {
			return false
		}
	} else if !proofIdentifier.MatchString(account.GrantEpoch) {
		return false
	}
	seen := make(map[[32]byte]bool, v2SessionCap+1)
	check := func(token V2Token) bool {
		if token.IssuedAt.IsZero() {
			return token == (V2Token{})
		}
		if token.Digest == ([32]byte{}) || token.ExpiresAt.IsZero() || !token.ExpiresAt.After(token.IssuedAt) ||
			token.IssuedAt.Year() < 1 || token.IssuedAt.Year() > 9999 || token.ExpiresAt.Year() < 1 || token.ExpiresAt.Year() > 9999 ||
			token.MonoUntil <= 0 || !proofIdentifier.MatchString(token.Epoch) || token.AccountEpoch == 0 || token.DeviceEpoch == 0 || seen[token.Digest] {
			return false
		}
		seen[token.Digest] = true
		return true
	}
	for _, token := range account.Access {
		if !check(token) {
			return false
		}
	}
	if !check(account.Refresh.V2Token) {
		return false
	}
	if account.Refresh.IssuedAt.IsZero() {
		if account.Refresh.LinkedAccess != ([32]byte{}) {
			return false
		}
	} else if account.Refresh.LinkedAccess == ([32]byte{}) || account.access(account.Refresh.LinkedAccess) == nil {
		return false
	}
	device := account.Device
	if device.ID == "" {
		return device.AccountID == "" && len(device.PublicKey) == 0 && device.HWIDSignal == "" && !device.HWIDResetPending && !device.Revoked && device.RegisteredAt.IsZero() && len(seen) == 0
	}
	return device.AccountID == account.DiscordID && validDeviceID(device.ID) && len(device.PublicKey) == 32 &&
		(device.HWIDSignal == "" || lowerHex(device.HWIDSignal)) && !device.RegisteredAt.IsZero() && device.RegisteredAt.Year() >= 1 && device.RegisteredAt.Year() <= 9999
}

func validDeviceID(value string) bool {
	if len(value) != 32 {
		return false
	}
	decoded, err := hex.DecodeString(value)
	return err == nil && len(decoded) == 16 && hex.EncodeToString(decoded) == value
}

func (t *postgresV2Tx) verifyTokenIndex(accountID string, account *V2Account) error {
	expected := accountTokens(account)
	rows, err := t.tx.QueryContext(t.ctx, `SELECT token_digest,kind,slot,expires_at FROM public.v2_tokens WHERE account_id=$1 ORDER BY token_digest`, accountID)
	if err != nil {
		return ErrUnavailable
	}
	seen := make(map[string]bool, len(expected))
	for rows.Next() {
		var digest []byte
		var kind, slot int16
		var expires time.Time
		if err := rows.Scan(&digest, &kind, &slot, &expires); err != nil || len(digest) != 32 {
			_ = rows.Close()
			return ErrUnavailable
		}
		key := hex.EncodeToString(digest)
		item, ok := expected[key]
		if !ok || seen[key] || item.kind != kind || item.slot != slot || !item.expires.Equal(expires.UTC()) {
			_ = rows.Close()
			return ErrUnavailable
		}
		seen[key] = true
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return ErrUnavailable
	}
	if err := rows.Close(); err != nil || len(seen) != len(expected) {
		return ErrUnavailable
	}
	return nil
}

func cloneV2Account(a *V2Account) *V2Account {
	if a == nil {
		return nil
	}
	copy := *a
	copy.Device.PublicKey = append([]byte(nil), a.Device.PublicKey...)
	return &copy
}

func (t *postgresV2Tx) ConsumeSupportDecision(reference, subject string, generation uint64, expiresAt, now time.Time) error {
	if len(reference) != 32 || !validDiscordID(subject) || generation == 0 || generation > math.MaxInt64 || expiresAt.IsZero() || !expiresAt.After(now) {
		return ErrForbidden
	}
	if _, err := hex.DecodeString(reference); err != nil {
		return ErrForbidden
	}
	if _, err := t.tx.ExecContext(t.ctx, `INSERT INTO public.support_decisions(reference,account_id,generation,expires_at,consumed_at) VALUES($1,$2,$3,$4,NULL) ON CONFLICT(reference) DO NOTHING`, reference, subject, generation, expiresAt.UTC()); err != nil {
		return err
	}
	var consumed time.Time
	err := t.tx.QueryRowContext(t.ctx, `UPDATE public.support_decisions SET consumed_at=$5 WHERE reference=$1 AND account_id=$2 AND generation=$3 AND expires_at=$4 AND expires_at>$5 AND consumed_at IS NULL RETURNING consumed_at`, reference, subject, generation, expiresAt.UTC(), now.UTC()).Scan(&consumed)
	if errors.Is(err, sql.ErrNoRows) {
		return ErrForbidden
	}
	return err
}

func (t *postgresV2Tx) AcceptTime(now V2Time) error {
	if now.Lower.IsZero() || now.Upper.Before(now.Lower) || now.Epoch == "" || now.Lower.Before(t.accepted) || now.Lower.Before(t.owner.protected.AcceptedAt) {
		return ErrUnavailable
	}
	accepted := now.Lower.UTC().Truncate(time.Microsecond)
	if accepted.After(t.accepted) {
		t.accepted = accepted
	}
	return nil
}

func (t *postgresV2Tx) BeforeCommit(fn func() error) {
	if fn != nil && len(t.before) < 64 {
		t.before = append(t.before, fn)
	}
}

func (t *postgresV2Tx) Audit(event DiscordAudit) error {
	if len(t.audits) >= v2AuditLimit {
		return ErrUnavailable
	}
	event.At = event.At.UTC().Truncate(time.Microsecond)
	if !validAuditEvent(event) {
		return ErrInvalid
	}
	t.audits = append(t.audits, event)
	return nil
}

func (t *postgresV2Tx) save(ctx context.Context) error {
	for id, account := range t.accounts {
		if !t.dirty[id] && equalV2Account(t.original[id], account) {
			continue
		}
		if err := t.saveAccount(ctx, id, account); err != nil {
			return err
		}
	}
	return nil
}

func (t *postgresV2Tx) hasAccountChanges() bool {
	for id, account := range t.accounts {
		if t.dirty[id] || !equalV2Account(t.original[id], account) {
			return true
		}
	}
	return false
}

func equalV2Account(a, b *V2Account) bool {
	if a == nil || b == nil {
		return a == b
	}
	return subtle.ConstantTimeCompare(mustJSON(a), mustJSON(b)) == 1
}

func mustJSON(value any) []byte {
	raw, _ := json.Marshal(value)
	return raw
}

func (t *postgresV2Tx) saveAccount(ctx context.Context, id string, a *V2Account) error {
	if a.DiscordID != id || a.AccountEpoch == 0 || a.AccountEpoch > math.MaxInt64 || a.DeviceEpoch == 0 || a.DeviceEpoch > math.MaxInt64 || !validPersistedV2Account(a) {
		return ErrInvalid
	}
	res, err := t.tx.ExecContext(ctx, `UPDATE public.accounts SET disabled=$2,epoch=$3,device_epoch=$4 WHERE discord_id=$1`, id, a.Disabled, a.AccountEpoch, a.DeviceEpoch)
	if err != nil {
		return err
	} else if err := requireExactlyOneRow(res); err != nil {
		return err
	}
	old := t.original[id]
	d := a.Device
	if d.ID == "" {
		if old != nil && old.Device.ID != "" {
			return ErrUnavailable
		}
	} else {
		if d.AccountID != id || len(d.ID) != 32 || len(d.PublicKey) != 32 || d.RegisteredAt.IsZero() ||
			(d.HWIDSignal != "" && (len(d.HWIDSignal) != 64 || !lowerHex(d.HWIDSignal))) {
			return ErrInvalid
		}
		if old == nil || old.Device.ID == "" {
			res, err := t.tx.ExecContext(ctx, `INSERT INTO public.devices(device_id,account_id,public_key,hwid_signal,hwid_reset_pending,revoked,registered_at) VALUES($1,$2,$3,NULLIF($4,''),$5,$6,$7)`,
				d.ID, id, d.PublicKey, d.HWIDSignal, d.HWIDResetPending, d.Revoked, d.RegisteredAt.UTC())
			if err != nil {
				return err
			} else if err := requireExactlyOneRow(res); err != nil {
				return err
			}
		} else {
			if old.Device.ID != d.ID || subtle.ConstantTimeCompare(old.Device.PublicKey, d.PublicKey) != 1 {
				return ErrUnavailable
			}
			res, err := t.tx.ExecContext(ctx, `UPDATE public.devices SET hwid_signal=NULLIF($4,''),hwid_reset_pending=$5,revoked=$6 WHERE account_id=$1 AND device_id=$2 AND public_key=$3`, id, d.ID, d.PublicKey, d.HWIDSignal, d.HWIDResetPending, d.Revoked)
			if err != nil {
				return err
			}
			affected, err := res.RowsAffected()
			if err != nil {
				return err
			}
			if affected != 1 {
				return ErrConflict
			}
		}
	}
	state := persistedV2State{Version: 1, GrantEpoch: a.GrantEpoch, GrantRevision: a.GrantRevision, GrantMask: a.GrantMask, Access: a.Access, Refresh: a.Refresh}
	body, err := json.Marshal(state)
	if err != nil {
		return err
	}
	res, err = t.tx.ExecContext(ctx, `INSERT INTO public.v2_accounts(account_id,state) VALUES($1,$2) ON CONFLICT(account_id) DO UPDATE SET state=EXCLUDED.state,updated_at=statement_timestamp()`, id, body)
	if err != nil {
		return err
	} else if err := requireExactlyOneRow(res); err != nil {
		return err
	}
	oldTokens := accountTokens(old)
	newTokens := accountTokens(a)
	for key, item := range oldTokens {
		if _, ok := newTokens[key]; !ok {
			if _, err := t.tx.ExecContext(ctx, `INSERT INTO public.v2_token_tombstones(token_digest,account_id,kind,retired_at) VALUES($1,$2,$3,statement_timestamp()) ON CONFLICT(token_digest) DO NOTHING`, item.digest[:], id, item.kind); err != nil {
				return err
			}
		}
	}
	rows, err := t.tx.QueryContext(ctx, `DELETE FROM public.v2_tokens WHERE account_id=$1 RETURNING token_digest,kind,slot,expires_at`, id)
	if err != nil {
		return err
	}
	seen := make(map[string]bool, len(oldTokens))
	for rows.Next() {
		var digest []byte
		var kind, slot int16
		var expires time.Time
		if err := rows.Scan(&digest, &kind, &slot, &expires); err != nil {
			_ = rows.Close()
			return err
		}
		if len(digest) != 32 {
			_ = rows.Close()
			return fmt.Errorf("token index delete returned a digest with %d bytes, want 32", len(digest))
		}
		key := hex.EncodeToString(digest)
		item, ok := oldTokens[key]
		if !ok || seen[key] || item.kind != kind || item.slot != slot || !item.expires.Equal(expires.UTC()) {
			_ = rows.Close()
			return fmt.Errorf("token index delete returned an unexpected row")
		}
		seen[key] = true
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return err
	}
	if err := rows.Close(); err != nil {
		return err
	}
	if len(seen) != len(oldTokens) {
		return fmt.Errorf("token index delete returned %d rows, want %d", len(seen), len(oldTokens))
	}
	for _, item := range newTokens {
		res, err := t.tx.ExecContext(ctx, `INSERT INTO public.v2_tokens(token_digest,account_id,kind,slot,expires_at) VALUES($1,$2,$3,$4,$5)`, item.digest[:], id, item.kind, item.slot, item.expires)
		if err != nil {
			return err
		}
		affected, err := res.RowsAffected()
		if err != nil {
			return err
		}
		if affected != 1 {
			return ErrConflict
		}
		if _, err := t.tx.ExecContext(ctx, `DELETE FROM public.v2_token_tombstones WHERE token_digest=$1`, item.digest[:]); err != nil {
			return err
		}
	}
	if _, err := t.tx.ExecContext(ctx, `DELETE FROM public.v2_token_tombstones WHERE ctid IN (SELECT ctid FROM public.v2_token_tombstones WHERE account_id=$1 ORDER BY retired_at DESC,token_digest DESC OFFSET 32 LIMIT 1000)`, id); err != nil {
		return err
	}
	t.dirty[id] = false
	return nil
}

type tokenIndexEntry struct {
	digest  [32]byte
	kind    int16
	slot    int16
	expires time.Time
}

func accountTokens(a *V2Account) map[string]tokenIndexEntry {
	items := make(map[string]tokenIndexEntry, v2SessionCap+1)
	if a == nil {
		return items
	}
	for slot, token := range a.Access {
		if !token.IssuedAt.IsZero() {
			items[hex.EncodeToString(token.Digest[:])] = tokenIndexEntry{digest: token.Digest, kind: v2AccessKind, slot: int16(slot), expires: token.ExpiresAt.UTC()}
		}
	}
	if !a.Refresh.IssuedAt.IsZero() {
		items[hex.EncodeToString(a.Refresh.Digest[:])] = tokenIndexEntry{digest: a.Refresh.Digest, kind: v2RefreshKind, slot: 0, expires: a.Refresh.ExpiresAt.UTC()}
	}
	return items
}

func lowerHex(value string) bool {
	decoded, err := hex.DecodeString(value)
	return err == nil && len(decoded) == 32 && hex.EncodeToString(decoded) == value
}

func appendV2Audit(ctx context.Context, tx *sql.Tx, current AuditCheckpoint, events []DiscordAudit) (AuditCheckpoint, error) {
	if len(events) > v2AuditLimit {
		return current, ErrUnavailable
	}
	var sequence, eventID int64
	var digest []byte
	if err := tx.QueryRowContext(ctx, `SELECT sequence,event_id,event_hash FROM public.v2_audit_checkpoint WHERE singleton FOR UPDATE`).Scan(&sequence, &eventID, &digest); err != nil {
		return current, err
	}
	if sequence < 0 || eventID < 0 || len(digest) != 32 || uint64(sequence) != current.Head.Sequence || uint64(eventID) != current.Head.EventID || string(digest) != string(current.Head.Digest[:]) {
		return current, ErrUnavailable
	}
	anchor := current.Head
	lastID := current.LastEventID
	for _, input := range events {
		input.At = input.At.UTC().Truncate(time.Microsecond)
		if !validAuditEvent(input) || lastID == math.MaxUint64 || lastID >= math.MaxInt64 {
			return current, ErrUnavailable
		}
		lastID++
		event := AuditEvent{ID: lastID, DiscordAudit: input}
		record := auditRecord(anchor, event)
		body, err := json.Marshal(event)
		if err != nil || len(body) > 4096 {
			return current, ErrUnavailable
		}
		res, err := tx.ExecContext(ctx, `INSERT INTO public.v2_audit_events(sequence,event_id,event_body,previous_hash,event_hash,created_at) VALUES($1,$2,$3,$4,$5,$6)`,
			recordSeq(anchor), event.ID, body, record.Previous[:], record.Hash[:], event.At.UTC())
		if err != nil {
			return current, err
		} else if err := requireExactlyOneRow(res); err != nil {
			return current, err
		}
		anchor = AuditAnchor{Sequence: anchor.Sequence + 1, EventID: event.ID, Digest: record.Hash}
	}
	if len(events) != 0 {
		res, err := tx.ExecContext(ctx, `UPDATE public.v2_audit_checkpoint SET sequence=$1,event_id=$2,event_hash=$3 WHERE singleton`, anchor.Sequence, anchor.EventID, anchor.Digest[:])
		if err != nil {
			return current, err
		} else if err := requireExactlyOneRow(res); err != nil {
			return current, err
		}
	}
	return AuditCheckpoint{Prefix: current.Prefix, Head: anchor, LastEventID: lastID}, nil
}

func recordSeq(anchor AuditAnchor) uint64 { return anchor.Sequence + 1 }

func (p *PostgresV2Store) CreateDiscord(ctx context.Context, claim DiscordClaim, now time.Time, mono time.Duration) error {
	if p == nil || p.AdmissionClosed() || ctx.Err() != nil || claim.ID == "" || claim.State == "" || claim.Epoch == "" || claim.ExpiresAt.IsZero() || claim.MonoUntil <= mono {
		return ErrUnavailable
	}
	// The key columns are varchar(64), which silently drops excess trailing
	// spaces: a longer value would be stored under a key its payload does not name.
	if utf8.RuneCountInString(claim.ID) > 64 || utf8.RuneCountInString(claim.State) > 64 || utf8.RuneCountInString(claim.Epoch) > 64 {
		return ErrInvalid
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.AdmissionClosed() {
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		return ErrUnavailable
	}
	defer tx.Rollback()
	if err := lockV2(tx, ctx); err != nil {
		return ErrUnavailable
	}
	state, err := loadV2ServiceState(ctx, tx, true)
	if err != nil || !state.reconciled || state.accepted.Before(p.protected.AcceptedAt) || now.Before(state.accepted) || now.Before(p.protected.AcceptedAt) {
		p.failClosed()
		return ErrUnavailable
	}
	rows, err := tx.QueryContext(ctx, `DELETE FROM public.v2_discord_claims WHERE expires_at<=$1 RETURNING claim_id`, now.UTC())
	if err != nil {
		return ErrUnavailable
	}
	swept, err := scanDeletedClaimIDs(rows)
	if err != nil {
		return ErrUnavailable
	}
	payload, err := encodeDiscordClaim(claim)
	if err != nil {
		return ErrInvalid
	}
	start, browser := nullableDigest(claim.Start), nullableDigest(claim.Browser)
	res, err := tx.ExecContext(ctx, `INSERT INTO public.v2_discord_claims(claim_id,state,epoch,expires_at,phase,start_digest,browser_digest,payload) VALUES($1,$2,$3,$4,$5,$6,$7,$8)`,
		claim.ID, claim.State, claim.Epoch, claim.ExpiresAt.UTC(), claim.Phase, start, browser, payload)
	if err != nil {
		return ErrConflict
	} else if err := requireExactlyOneRow(res); err != nil {
		return ErrConflict
	}
	event := v2InternalAudit(now, "discord.challenge", "allow", "created", claim.ID)
	next := p.protected
	next.Audit, err = appendV2Audit(ctx, tx, p.protected.Audit, []DiscordAudit{event})
	if err != nil {
		return ErrUnavailable
	}
	if err := tx.Commit(); err != nil {
		p.failClosed()
		return ErrUnavailable
	}
	// The sweep is committed, so its rows' cached codes go now. A failed commit
	// keeps the cache, because the sweep may not have been committed.
	evictDiscordCodes(p.codes, swept)
	if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
		p.failClosed()
		return ErrUnavailable
	}
	p.protected = next
	return nil
}

func (p *PostgresV2Store) UpdateDiscord(ctx context.Context, selector DiscordSelector, visit func(*DiscordClaim, DiscordTransaction) error) error {
	if p == nil || visit == nil || p.AdmissionClosed() || ctx.Err() != nil {
		return ErrUnavailable
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.AdmissionClosed() {
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		return ErrUnavailable
	}
	defer tx.Rollback()
	if err := lockV2(tx, ctx); err != nil {
		return ErrUnavailable
	}
	state, err := loadV2ServiceState(ctx, tx, true)
	if err != nil || !state.reconciled || state.accepted.Before(p.protected.AcceptedAt) {
		p.failClosed()
		return ErrUnavailable
	}
	work := newPostgresV2Tx(ctx, p, tx, state.accepted)
	claimKey, claim, found, err := p.loadDiscordClaim(ctx, tx, selector)
	if err != nil {
		if errors.Is(err, errDiscordClaimKeyMismatch) {
			p.failClosed()
		}
		return ErrUnavailable
	}
	if found {
		if code := p.codes[claimKey]; code != "" {
			claim.Code = code
		}
	}
	priorClaim := claim
	var ptr *DiscordClaim
	if found {
		ptr = &claim
	}
	// claimWriteFailure rolls back the claim transaction and preserves staged
	// denials. ErrV2NotCommitted is returned only when both steps are proven.
	claimWriteFailure := func() error {
		rollbackErr := tx.Rollback()
		preserveErr := p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		if rollbackErr != nil || preserveErr != nil {
			return ErrUnavailable
		}
		return ErrV2NotCommitted
	}
	if callbackErr := p.guardV2Call(ctx, tx, work, func() error { return visit(ptr, work) }); callbackErr != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return fmt.Errorf("%w: %w", ErrV2NotCommitted, callbackErr)
	}
	// The visitor may not rebind the transaction to another claim. This check
	// precedes every early return so a rebind always preserves denials and fences.
	if found && claim.ID != claimKey {
		return claimWriteFailure()
	}
	if err := ctx.Err(); err != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return ErrV2NotCommitted
	}
	claimChanged := found && discordClaimChanged(priorClaim, claim)
	if (claimChanged || work.hasAccountChanges()) && len(work.audits) == 0 && !work.accepted.After(state.accepted) {
		_ = tx.Rollback()
		return ErrV2NotCommitted
	}
	if err := p.guardV2Call(ctx, tx, work, func() error {
		for _, before := range work.before {
			if err := before(); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return ErrV2NotCommitted
	}
	if err := work.save(ctx); err != nil {
		_ = tx.Rollback()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return ErrV2NotCommitted
	}
	// Commit hooks may not rebind it either. No caller code runs after this check,
	// so the row write and the code cache below can only use the locked row key.
	if found && claim.ID != claimKey {
		return claimWriteFailure()
	}
	var next ProtectedCheckpoint = p.protected
	if found && claimChanged {
		newCode := claim.Code
		claim.Code = ""
		payload, err := encodeDiscordClaim(claim)
		claim.Code = newCode
		if err != nil {
			return claimWriteFailure()
		}
		start, browser := nullableDigest(claim.Start), nullableDigest(claim.Browser)
		if res, err := tx.ExecContext(ctx, `UPDATE public.v2_discord_claims SET state=$2,epoch=$3,expires_at=$4,phase=$5,start_digest=$6,browser_digest=$7,payload=$8 WHERE claim_id=$1`,
			claimKey, claim.State, claim.Epoch, claim.ExpiresAt.UTC(), claim.Phase, start, browser, payload); err != nil {
			return claimWriteFailure()
		} else if err := requireExactlyOneRow(res); err != nil {
			return claimWriteFailure()
		}
	}
	if len(work.audits) != 0 {
		next.Audit, err = appendV2Audit(ctx, tx, p.protected.Audit, work.audits)
		if err != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrV2NotCommitted
		}
	}
	if work.accepted.After(state.accepted) {
		res, err := tx.ExecContext(ctx, `UPDATE public.v2_service_state SET accepted_at=$1 WHERE singleton`, work.accepted)
		if err != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrV2NotCommitted
		} else if err := requireExactlyOneRow(res); err != nil {
			_ = tx.Rollback()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrV2NotCommitted
		}
		next.AcceptedAt = work.accepted
	}
	if err := tx.Commit(); err != nil {
		p.failClosed()
		p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
		return ErrUnavailable
	}
	if next != p.protected {
		if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
			p.failClosed()
			p.preserveDenialsLocked(ctx, work.audits, p.protected.Audit.LastEventID)
			return ErrUnavailable
		}
		p.protected = next
	}
	if found && claimChanged {
		commitDiscordCodeCache(p.codes, claim)
	}
	return nil
}

// errDiscordClaimKeyMismatch reports a locked row whose payload names another
// claim. The caller must fail closed rather than trust either key.
var errDiscordClaimKeyMismatch = errors.New("discord claim payload ID differs from row key")

// loadDiscordClaim returns the locked row key together with its decoded claim.
// Writes are keyed by that row key, never by a payload field.
func (p *PostgresV2Store) loadDiscordClaim(ctx context.Context, tx *sql.Tx, selector DiscordSelector) (string, DiscordClaim, bool, error) {
	var query string
	var arg any
	switch {
	case selector.ID != "" && selector.State == "" && selector.Browser == ([32]byte{}) && selector.Start == ([32]byte{}):
		query, arg = `SELECT claim_id,payload FROM public.v2_discord_claims WHERE claim_id=$1 FOR UPDATE`, selector.ID
	case selector.ID == "" && selector.State != "" && selector.Browser == ([32]byte{}) && selector.Start == ([32]byte{}):
		query, arg = `SELECT claim_id,payload FROM public.v2_discord_claims WHERE state=$1 FOR UPDATE`, selector.State
	case selector.ID == "" && selector.State == "" && selector.Browser != ([32]byte{}) && selector.Start == ([32]byte{}):
		query, arg = `SELECT claim_id,payload FROM public.v2_discord_claims WHERE browser_digest=$1 FOR UPDATE`, selector.Browser[:]
	case selector.ID == "" && selector.State == "" && selector.Browser == ([32]byte{}) && selector.Start != ([32]byte{}):
		query, arg = `SELECT claim_id,payload FROM public.v2_discord_claims WHERE start_digest=$1 FOR UPDATE`, selector.Start[:]
	default:
		return "", DiscordClaim{}, false, ErrInvalid
	}
	var key string
	var raw []byte
	err := tx.QueryRowContext(ctx, query, arg).Scan(&key, &raw)
	if errors.Is(err, sql.ErrNoRows) {
		return "", DiscordClaim{}, false, nil
	}
	if err != nil {
		return "", DiscordClaim{}, false, err
	}
	var claim DiscordClaim
	if json.Unmarshal(raw, &claim) != nil || claim.ID == "" || claim.Epoch == "" || claim.State == "" {
		return "", DiscordClaim{}, false, ErrUnavailable
	}
	if claim.ID != key {
		return "", DiscordClaim{}, false, errDiscordClaimKeyMismatch
	}
	return key, claim, true, nil
}

func encodeDiscordClaim(claim DiscordClaim) ([]byte, error) {
	claim.Code = ""
	raw, err := json.Marshal(claim)
	if err != nil || len(raw) > 8192 {
		return nil, ErrInvalid
	}
	return raw, nil
}

func nullableDigest(digest [32]byte) any {
	if digest == ([32]byte{}) {
		return nil
	}
	return digest[:]
}

func (p *PostgresV2Store) InvalidateDiscord(ctx context.Context, epoch string) error {
	if p == nil || epoch == "" || p.AdmissionClosed() {
		return ErrInvalid
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.AdmissionClosed() {
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		return ErrUnavailable
	}
	defer tx.Rollback()
	if err := lockV2(tx, ctx); err != nil {
		return ErrUnavailable
	}
	state, err := loadV2ServiceState(ctx, tx, true)
	if err != nil || !state.reconciled || state.accepted.Before(p.protected.AcceptedAt) {
		p.failClosed()
		return ErrUnavailable
	}
	rows, err := tx.QueryContext(ctx, `DELETE FROM public.v2_discord_claims WHERE epoch=$1 RETURNING claim_id`, epoch)
	if err != nil {
		return ErrUnavailable
	}
	deletedIDs, err := scanDeletedClaimIDs(rows)
	if err != nil {
		return ErrUnavailable
	}
	if len(deletedIDs) == 0 {
		return tx.Commit()
	}
	when := time.Now().UTC().Truncate(time.Microsecond)
	if when.Before(state.accepted) || when.Before(p.protected.AcceptedAt) {
		p.failClosed()
		return ErrUnavailable
	}
	event := v2InternalAudit(when, "discord.invalidate", "allow", "epoch", epoch)
	next := p.protected
	next.Audit, err = appendV2Audit(ctx, tx, p.protected.Audit, []DiscordAudit{event})
	if err != nil {
		return ErrUnavailable
	}
	if err := tx.Commit(); err != nil {
		p.failClosed()
		return ErrUnavailable
	}
	// Only now is the epoch DELETE committed, so only now are its codes evicted.
	evictDiscordCodes(p.codes, deletedIDs)
	if err := p.checkpoint.AdvanceProtected(ctx, p.protected, next); err != nil {
		p.failClosed()
		return ErrUnavailable
	}
	p.protected = next
	return nil
}

func v2InternalAudit(at time.Time, action, outcome, reason, reference string) DiscordAudit {
	pseudonym := func(value string) string {
		digest := sha256.Sum256([]byte("motchi.v2.internal:" + value))
		return hex.EncodeToString(digest[:16])
	}
	return DiscordAudit{At: at.UTC().Truncate(time.Microsecond), Actor: pseudonym(action), Subject: pseudonym(reference),
		Action: action, Outcome: outcome, Reason: reason}
}

var _ V2Repository = (*PostgresV2Store)(nil)
var _ DurableV2Repository = (*PostgresV2Store)(nil)
var _ AuditWriter = (*PostgresV2Store)(nil)
