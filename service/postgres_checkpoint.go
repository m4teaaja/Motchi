package service

import (
	"bytes"
	"context"
	"database/sql"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"time"
)

//go:embed migrations/checkpoint/001_checkpoint.sql
var checkpointMigration string

type checkpointAnchorWire struct {
	Sequence uint64 `json:"sequence"`
	EventID  uint64 `json:"eventId"`
	Digest   string `json:"digest"`
}

type protectedCheckpointWire struct {
	Journal struct {
		Generation uint64               `json:"generation"`
		Head       checkpointAnchorWire `json:"head"`
		Retired    checkpointAnchorWire `json:"retired"`
	} `json:"journal"`
	Audit struct {
		Prefix      checkpointAnchorWire `json:"prefix"`
		Head        checkpointAnchorWire `json:"head"`
		LastEventID uint64               `json:"lastEventId"`
	} `json:"audit"`
	AcceptedAt   string `json:"acceptedAt"`
	InventoryPin string `json:"inventoryPin"`
}

// PostgresCheckpointStore uses a second PostgreSQL cluster/database. Runtime
// credentials receive EXECUTE on fixed-definer CAS functions and no table DML.
type PostgresCheckpointStore struct{ DB *sql.DB }

func NewPostgresCheckpointStore(db *sql.DB) (*PostgresCheckpointStore, error) {
	if db == nil {
		return nil, ErrInvalid
	}
	return &PostgresCheckpointStore{DB: db}, nil
}

func (p *PostgresCheckpointStore) Migrate(ctx context.Context) error {
	if p == nil || p.DB == nil {
		return ErrUnavailable
	}
	tx, err := p.DB.BeginTx(ctx, nil)
	if err != nil {
		return err
	}
	defer tx.Rollback()
	if _, err := tx.ExecContext(ctx, `SET LOCAL ROLE motchi_checkpoint_owner`); err != nil {
		return ErrUnavailable
	}
	for _, statement := range splitSQL(checkpointMigration) {
		if _, err := tx.ExecContext(ctx, statement); err != nil {
			return err
		}
	}
	return tx.Commit()
}

func (p *PostgresCheckpointStore) LoadProtected(ctx context.Context) (ProtectedCheckpoint, error) {
	if p == nil || p.DB == nil {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	var raw []byte
	if err := p.DB.QueryRowContext(ctx, `SELECT motchi_checkpoint.load_state()`).Scan(&raw); err != nil {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	if !uniqueJSON(raw) || !validCheckpointWireShape(raw) {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	var wire protectedCheckpointWire
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	if decoder.Decode(&wire) != nil || decoder.Decode(new(any)) != io.EOF {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	state, err := wire.value()
	if err != nil {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	return state, nil
}

func (p *PostgresCheckpointStore) AdvanceProtected(ctx context.Context, expected, next ProtectedCheckpoint) error {
	if p == nil || p.DB == nil || !validProtectedAdvance(expected, next) {
		return ErrUnavailable
	}
	oldWire, err := wireProtected(expected)
	if err != nil {
		return ErrUnavailable
	}
	newWire, err := wireProtected(next)
	if err != nil {
		return ErrUnavailable
	}
	oldJSON, _ := json.Marshal(oldWire)
	newJSON, _ := json.Marshal(newWire)
	var changed bool
	if err := p.DB.QueryRowContext(ctx, `SELECT motchi_checkpoint.advance_state($1::jsonb,$2::jsonb)`, oldJSON, newJSON).Scan(&changed); err != nil {
		return fmt.Errorf("%w: checkpoint CAS statement failed: %v", ErrUnavailable, err)
	}
	if !changed {
		return ErrUnavailable
	}
	return nil
}

func (p *PostgresCheckpointStore) Load(ctx context.Context) (JournalCheckpoint, error) {
	state, err := p.LoadProtected(ctx)
	return state.Journal, err
}

func (p *PostgresCheckpointStore) Advance(ctx context.Context, expected, next JournalCheckpoint) error {
	state, err := p.LoadProtected(ctx)
	if err != nil || state.Journal != expected {
		return ErrUnavailable
	}
	advanced := state
	advanced.Journal = next
	return p.AdvanceProtected(ctx, state, advanced)
}

func wireProtected(state ProtectedCheckpoint) (protectedCheckpointWire, error) {
	var wire protectedCheckpointWire
	var err error
	wire.Journal.Generation = state.Journal.Generation
	wire.Journal.Head, err = anchorWire(state.Journal.Head)
	if err != nil {
		return wire, err
	}
	wire.Journal.Retired, err = anchorWire(state.Journal.Retired)
	if err != nil {
		return wire, err
	}
	wire.Audit.Prefix, err = anchorWire(state.Audit.Prefix)
	if err != nil {
		return wire, err
	}
	wire.Audit.Head, err = anchorWire(state.Audit.Head)
	if err != nil {
		return wire, err
	}
	wire.Audit.LastEventID = state.Audit.LastEventID
	wire.AcceptedAt = state.AcceptedAt.UTC().Format("2006-01-02T15:04:05.000000Z")
	wire.InventoryPin = state.InventoryPin
	return wire, nil
}

func anchorWire(anchor AuditAnchor) (checkpointAnchorWire, error) {
	return checkpointAnchorWire{Sequence: anchor.Sequence, EventID: anchor.EventID, Digest: hex.EncodeToString(anchor.Digest[:])}, nil
}

func (wire protectedCheckpointWire) value() (ProtectedCheckpoint, error) {
	journalHead, err := wire.Journal.Head.value()
	if err != nil {
		return ProtectedCheckpoint{}, err
	}
	journalRetired, err := wire.Journal.Retired.value()
	if err != nil {
		return ProtectedCheckpoint{}, err
	}
	auditPrefix, err := wire.Audit.Prefix.value()
	if err != nil {
		return ProtectedCheckpoint{}, err
	}
	auditHead, err := wire.Audit.Head.value()
	if err != nil {
		return ProtectedCheckpoint{}, err
	}
	accepted, err := time.Parse("2006-01-02T15:04:05.000000Z", wire.AcceptedAt)
	if err != nil {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	if wire.InventoryPin != "" && (len(wire.InventoryPin) != 64 || !lowerHex(wire.InventoryPin)) {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	state := ProtectedCheckpoint{Journal: JournalCheckpoint{Generation: wire.Journal.Generation, Head: journalHead, Retired: journalRetired},
		Audit: AuditCheckpoint{Prefix: auditPrefix, Head: auditHead, LastEventID: wire.Audit.LastEventID}, AcceptedAt: accepted.UTC(), InventoryPin: wire.InventoryPin}
	if !validCheckpointState(state) {
		return ProtectedCheckpoint{}, ErrUnavailable
	}
	return state, nil
}

func (wire checkpointAnchorWire) value() (AuditAnchor, error) {
	if len(wire.Digest) != 64 {
		return AuditAnchor{}, ErrUnavailable
	}
	raw, err := hex.DecodeString(wire.Digest)
	if err != nil {
		return AuditAnchor{}, err
	}
	var digest [32]byte
	copy(digest[:], raw)
	if wire.Sequence == 0 && (wire.EventID != 0 || digest != ([32]byte{})) || wire.Sequence > 0 && (wire.EventID < wire.Sequence || digest == ([32]byte{})) {
		return AuditAnchor{}, ErrUnavailable
	}
	return AuditAnchor{Sequence: wire.Sequence, EventID: wire.EventID, Digest: digest}, nil
}

func validProtectedAdvance(old, next ProtectedCheckpoint) bool {
	if next.AcceptedAt.Before(old.AcceptedAt) ||
		old.InventoryPin != "" && next.InventoryPin != old.InventoryPin ||
		next.InventoryPin != "" && (len(next.InventoryPin) != 64 || !lowerHex(next.InventoryPin)) ||
		next.Audit.LastEventID < old.Audit.LastEventID || next.Audit.Head.Sequence < old.Audit.Head.Sequence ||
		next.Audit.Head.EventID < old.Audit.Head.EventID || next.Audit.Prefix.Sequence < old.Audit.Prefix.Sequence ||
		next.Audit.Prefix.Sequence > next.Audit.Head.Sequence || next.Audit.Prefix.EventID < old.Audit.Prefix.EventID ||
		next.Audit.Head.EventID > next.Audit.LastEventID {
		return false
	}
	if !validCheckpointState(old) || !validCheckpointState(next) {
		return false
	}
	if next.Audit.Head.Sequence == old.Audit.Head.Sequence && next.Audit.Head != old.Audit.Head {
		return false
	}
	if next.Audit.Prefix.Sequence == old.Audit.Prefix.Sequence && next.Audit.Prefix != old.Audit.Prefix {
		return false
	}
	if next.Journal.Generation == old.Journal.Generation {
		if next.Journal.Retired != old.Journal.Retired || next.Journal.Head.Sequence < old.Journal.Head.Sequence || next.Journal.Head.EventID < old.Journal.Head.EventID {
			return false
		}
		if next.Journal.Head.Sequence == old.Journal.Head.Sequence && next.Journal.Head != old.Journal.Head {
			return false
		}
	} else if old.Journal.Generation != math.MaxUint64 && next.Journal.Generation == old.Journal.Generation+1 {
		if next.Journal.Head != (AuditAnchor{}) || next.Journal.Retired != old.Journal.Head {
			return false
		}
	} else {
		return false
	}
	return true
}

func validCheckpointWireShape(raw []byte) bool {
	root := releaseFields(raw, "journal audit acceptedAt inventoryPin")
	if root == nil {
		return false
	}
	journal := releaseFields(root["journal"], "generation head retired")
	audit := releaseFields(root["audit"], "prefix head lastEventId")
	if journal == nil || audit == nil {
		return false
	}
	for _, anchor := range []json.RawMessage{journal["head"], journal["retired"], audit["prefix"], audit["head"]} {
		if releaseFields(anchor, "sequence eventId digest") == nil {
			return false
		}
	}
	return true
}

func validCheckpointState(state ProtectedCheckpoint) bool {
	if state.AcceptedAt.Year() < 1 || state.AcceptedAt.Year() > 9999 ||
		state.InventoryPin != "" && (len(state.InventoryPin) != 64 || !lowerHex(state.InventoryPin)) {
		return false
	}
	validAnchor := func(anchor AuditAnchor) bool {
		if anchor.Sequence == 0 {
			return anchor.EventID == 0 && anchor.Digest == ([32]byte{})
		}
		return anchor.EventID >= anchor.Sequence && anchor.Digest != ([32]byte{})
	}
	return validAnchor(state.Journal.Head) && validAnchor(state.Journal.Retired) &&
		validAnchor(state.Audit.Prefix) && validAnchor(state.Audit.Head) &&
		state.Audit.Prefix.Sequence <= state.Audit.Head.Sequence && state.Audit.Prefix.EventID <= state.Audit.Head.EventID &&
		state.Audit.Head.EventID <= state.Audit.LastEventID
}

var _ JournalCheckpointStore = (*PostgresCheckpointStore)(nil)
var _ protectedCheckpointStore = (*PostgresCheckpointStore)(nil)
