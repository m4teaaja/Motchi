package service

import (
	"bytes"
	"context"
	"crypto/sha256"
	"database/sql"
	_ "embed"
	"encoding/hex"
	"sort"
	"strings"
	"time"
)

//go:embed migrations/001_identity.sql
var identityMigration string

//go:embed migrations/002_retention.sql
var retentionMigration string

//go:embed migrations/003_v2_audit.sql
var v2AuditMigration string

//go:embed migrations/004_support_decisions.sql
var supportDecisionMigration string

//go:embed migrations/005_support_decision_state.sql
var supportDecisionStateMigration string

//go:embed migrations/006_durable_v2.sql
var durableV2Migration string

type PostgresStore struct {
	DB    *sql.DB
	Clock Clock
}

func (p *PostgresStore) now() time.Time {
	if p.Clock != nil {
		return p.Clock.Now()
	}
	return time.Now()
}
func (p *PostgresStore) Migrate(ctx context.Context) error {
	if p == nil || p.DB == nil {
		return ErrUnavailable
	}
	if _, e := p.DB.ExecContext(ctx, `CREATE TABLE IF NOT EXISTS motchi_schema_migrations(version integer PRIMARY KEY,applied_at timestamptz NOT NULL DEFAULT now())`); e != nil {
		return e
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	var lock string
	if e = tx.QueryRowContext(ctx, `SELECT pg_advisory_xact_lock(774118203)::text`).Scan(&lock); e != nil {
		return e
	}
	var v int
	if e = tx.QueryRowContext(ctx, `SELECT COALESCE(MAX(version),0) FROM motchi_schema_migrations`).Scan(&v); e != nil {
		return e
	}
	migrations := []string{identityMigration, retentionMigration, v2AuditMigration, supportDecisionMigration, supportDecisionStateMigration, durableV2Migration}
	if v > len(migrations) {
		return ErrUnavailable
	}
	for i := v; i < len(migrations); i++ {
		for _, q := range splitSQL(migrations[i]) {
			if _, e = tx.ExecContext(ctx, q); e != nil {
				return e
			}
		}
		if _, e = tx.ExecContext(ctx, `INSERT INTO motchi_schema_migrations(version) VALUES($1)`, i+1); e != nil {
			return e
		}
	}
	return tx.Commit()
}
func splitSQL(sqlText string) []string {
	var out []string
	start := 0
	quoted := false
	lineComment := false
	for i := 0; i < len(sqlText); i++ {
		if lineComment {
			if sqlText[i] == '\n' {
				lineComment = false
			}
			continue
		}
		if !quoted && i+1 < len(sqlText) && sqlText[i:i+2] == "--" {
			lineComment = true
			i++
			continue
		}
		if i+1 < len(sqlText) && sqlText[i:i+2] == "$$" {
			quoted = !quoted
			i++
			continue
		}
		if sqlText[i] == ';' && !quoted {
			q := strings.TrimSpace(sqlText[start:i])
			if q != "" {
				out = append(out, q)
			}
			start = i + 1
		}
	}
	if q := strings.TrimSpace(sqlText[start:]); q != "" {
		out = append(out, q)
	}
	return out
}
func (p *PostgresStore) CreateChallenge(ctx context.Context, c Challenge) error {
	_, e := p.DB.ExecContext(ctx, `INSERT INTO device_challenges(id,nonce,state,expires_at) VALUES($1,$2,$3,$4)`, c.ID, c.Nonce, c.State, c.ExpiresAt)
	return e
}
func (p *PostgresStore) ConsumeChallenge(ctx context.Context, id string, now time.Time) (Challenge, error) {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return Challenge{}, e
	}
	defer tx.Rollback()
	var c Challenge
	e = tx.QueryRowContext(ctx, `DELETE FROM device_challenges WHERE id=$1 AND expires_at>$2 RETURNING id,nonce,state,expires_at`, id, now).Scan(&c.ID, &c.Nonce, &c.State, &c.ExpiresAt)
	if e == sql.ErrNoRows {
		return Challenge{}, ErrUnauth
	}
	if e != nil {
		return Challenge{}, e
	}
	return c, tx.Commit()
}
func (p *PostgresStore) AccountByDiscord(ctx context.Context, id string) (Account, error) {
	var a Account
	e := p.DB.QueryRowContext(ctx, `SELECT discord_id,disabled,epoch FROM accounts WHERE discord_id=$1`, id).Scan(&a.ID, &a.Disabled, &a.Epoch)
	a.DiscordID = id
	if e == sql.ErrNoRows {
		return a, ErrNotFound
	}
	return a, e
}
func (p *PostgresStore) CreateAccount(ctx context.Context, id string) (Account, error) {
	if id == "" || len(id) > 32 {
		return Account{}, ErrInvalid
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return Account{}, e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return Account{}, e
	}
	var a Account
	e = tx.QueryRowContext(ctx, `INSERT INTO accounts(discord_id) VALUES($1) ON CONFLICT(discord_id) DO NOTHING RETURNING discord_id,disabled,epoch`, id).Scan(&a.ID, &a.Disabled, &a.Epoch)
	if e == sql.ErrNoRows {
		if e = tx.Rollback(); e != nil {
			return a, e
		}
		return p.AccountByDiscord(ctx, id)
	}
	if e != nil {
		return a, e
	}
	a.DiscordID = id
	if e = appendAudit(ctx, tx, id, "account.created", "success", "discord_oauth"); e != nil {
		return a, e
	}
	return a, tx.Commit()
}
func (p *PostgresStore) DeviceByAccount(ctx context.Context, id string) (Device, error) {
	var d Device
	e := p.DB.QueryRowContext(ctx, `SELECT device_id,account_id,public_key,COALESCE(hwid_signal,''),hwid_reset_pending,revoked,registered_at FROM devices WHERE account_id=$1`, id).Scan(&d.ID, &d.AccountID, &d.PublicKey, &d.HWIDSignal, &d.HWIDResetPending, &d.Revoked, &d.RegisteredAt)
	if e == sql.ErrNoRows {
		return d, ErrNotFound
	}
	return d, e
}
func (p *PostgresStore) RegisterDevice(ctx context.Context, d Device) error {
	if len(d.HWIDSignal) != 64 {
		return ErrInvalid
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return e
	}
	var enabled bool
	if e = tx.QueryRowContext(ctx, `SELECT NOT disabled FROM accounts WHERE discord_id=$1 FOR UPDATE`, d.AccountID).Scan(&enabled); e != nil {
		return e
	}
	if !enabled {
		return ErrForbidden
	}
	res, e := tx.ExecContext(ctx, `INSERT INTO devices(device_id,account_id,public_key,hwid_signal,registered_at) VALUES($1,$2,$3,$4,$5) ON CONFLICT DO NOTHING`, d.ID, d.AccountID, d.PublicKey, d.HWIDSignal, d.RegisteredAt)
	if e != nil {
		return e
	}
	if n, err := res.RowsAffected(); err != nil || n != 1 {
		return ErrConflict
	}
	if e = appendAudit(ctx, tx, d.AccountID, "device.register", "success", "device="+d.ID); e != nil {
		return e
	}
	return tx.Commit()
}
func (p *PostgresStore) Issue(ctx context.Context, s Session, r *Refresh, old []byte, cap int) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	var epoch int64
	var disabled bool
	e = tx.QueryRowContext(ctx, `SELECT epoch,disabled FROM accounts WHERE discord_id=$1 FOR UPDATE`, s.AccountID).Scan(&epoch, &disabled)
	if e != nil || disabled || epoch != s.Epoch {
		return ErrUnauth
	}
	var bound bool
	if e = tx.QueryRowContext(ctx, `SELECT NOT revoked AND NOT hwid_reset_pending AND hwid_signal IS NOT NULL FROM devices WHERE device_id=$1 AND account_id=$2 FOR UPDATE`, s.DeviceID, s.AccountID).Scan(&bound); e != nil || !bound {
		return ErrForbidden
	}
	var n int
	if e = tx.QueryRowContext(ctx, `SELECT count(*) FROM access_sessions WHERE account_id=$1 AND revoked=false AND expires_at>$2`, s.AccountID, p.now()).Scan(&n); e != nil {
		return e
	}
	if n >= cap {
		return ErrCapacity
	}
	var oldExpiry time.Time
	var generation int64
	if r != nil {
		// An interactive reauthentication replaces even an expired row in the
		// unique slot. A refresh must replace exactly its still-live predecessor.
		var digest []byte
		err := tx.QueryRowContext(ctx, `SELECT token_digest,generation,expires_at FROM refresh_tokens WHERE account_id=$1 AND device_id=$2 AND revoked=false FOR UPDATE`, s.AccountID, s.DeviceID).Scan(&digest, &generation, &oldExpiry)
		if err != nil && err != sql.ErrNoRows {
			return err
		}
		if len(old) > 0 && (!bytes.Equal(old, digest) || !oldExpiry.After(p.now()) || r.Generation != generation+1) {
			return ErrUnauth
		}
		_, err = tx.ExecContext(ctx, `UPDATE refresh_tokens SET revoked=true WHERE account_id=$1 AND device_id=$2 AND revoked=false`, s.AccountID, s.DeviceID)
		if err != nil {
			return err
		}
	} else if len(old) > 0 {
		return ErrUnauth
	}
	_, e = tx.ExecContext(ctx, `INSERT INTO access_sessions(token_digest,account_id,device_id,epoch,expires_at) VALUES($1,$2,$3,$4,$5)`, s.Digest, s.AccountID, s.DeviceID, s.Epoch, s.ExpiresAt)
	if e != nil {
		return e
	}
	if r != nil {
		_, e = tx.ExecContext(ctx, `INSERT INTO refresh_tokens(token_digest,account_id,device_id,generation,expires_at) VALUES($1,$2,$3,$4,$5)`, r.Digest, s.AccountID, s.DeviceID, generation+1, r.ExpiresAt)
		if e != nil {
			return e
		}
	}
	if e = appendAudit(ctx, tx, s.AccountID, "session.issue", "success", "device="+s.DeviceID); e != nil {
		return e
	}
	if len(old) > 0 && !oldExpiry.After(p.now()) {
		return ErrUnauth
	}
	return tx.Commit()
}
func (p *PostgresStore) Session(ctx context.Context, digest []byte) (Session, Account, Device, error) {
	var s Session
	var a Account
	var d Device
	e := p.DB.QueryRowContext(ctx, `SELECT s.token_digest,s.account_id,s.device_id,s.epoch,s.expires_at,s.revoked,a.discord_id,a.disabled,a.epoch,d.public_key,COALESCE(d.hwid_signal,''),d.hwid_reset_pending,d.revoked,d.registered_at FROM access_sessions s JOIN accounts a ON a.discord_id=s.account_id JOIN devices d ON d.device_id=s.device_id WHERE s.token_digest=$1`, digest).Scan(&s.Digest, &s.AccountID, &s.DeviceID, &s.Epoch, &s.ExpiresAt, &s.Revoked, &a.DiscordID, &a.Disabled, &a.Epoch, &d.PublicKey, &d.HWIDSignal, &d.HWIDResetPending, &d.Revoked, &d.RegisteredAt)
	a.ID = s.AccountID
	d.ID = s.DeviceID
	d.AccountID = s.AccountID
	if e == sql.ErrNoRows {
		return s, a, d, ErrUnauth
	}
	return s, a, d, e
}
func (p *PostgresStore) RevokeSession(ctx context.Context, digest []byte) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	var account, device string
	e = tx.QueryRowContext(ctx, `UPDATE access_sessions SET revoked=true WHERE token_digest=$1 AND revoked=false RETURNING account_id,device_id`, digest).Scan(&account, &device)
	if e == sql.ErrNoRows {
		return ErrUnauth
	}
	if e != nil {
		return e
	}
	if e = appendAudit(ctx, tx, account, "session.revoke", "success", "device="+device); e != nil {
		return e
	}
	return tx.Commit()
}
func (p *PostgresStore) Refresh(ctx context.Context, digest []byte) (Refresh, Account, Device, error) {
	var r Refresh
	var a Account
	var d Device
	e := p.DB.QueryRowContext(ctx, `SELECT r.token_digest,r.account_id,r.device_id,r.expires_at,r.revoked,r.generation,a.discord_id,a.disabled,a.epoch,d.public_key,COALESCE(d.hwid_signal,''),d.hwid_reset_pending,d.revoked,d.registered_at FROM refresh_tokens r JOIN accounts a ON a.discord_id=r.account_id JOIN devices d ON d.device_id=r.device_id WHERE r.token_digest=$1`, digest).Scan(&r.Digest, &r.AccountID, &r.DeviceID, &r.ExpiresAt, &r.Revoked, &r.Generation, &a.DiscordID, &a.Disabled, &a.Epoch, &d.PublicKey, &d.HWIDSignal, &d.HWIDResetPending, &d.Revoked, &d.RegisteredAt)
	a.ID = r.AccountID
	d.ID = r.DeviceID
	d.AccountID = r.AccountID
	if e == sql.ErrNoRows {
		return r, a, d, ErrUnauth
	}
	return r, a, d, e
}
func (p *PostgresStore) ListDevices(ctx context.Context, account string) ([]Device, error) {
	rows, e := p.DB.QueryContext(ctx, `SELECT device_id,account_id,public_key,COALESCE(hwid_signal,''),hwid_reset_pending,revoked,registered_at FROM devices WHERE account_id=$1 ORDER BY registered_at`, account)
	if e != nil {
		return nil, e
	}
	defer rows.Close()
	out := []Device{}
	for rows.Next() {
		var d Device
		if e = rows.Scan(&d.ID, &d.AccountID, &d.PublicKey, &d.HWIDSignal, &d.HWIDResetPending, &d.Revoked, &d.RegisteredAt); e != nil {
			return nil, e
		}
		out = append(out, d)
	}
	return out, rows.Err()
}
func (p *PostgresStore) ResetHWID(ctx context.Context, account, actor, reason string, expectedEpoch uint64, decision SupportDecision, actorDigest []byte) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return e
	}
	// Lock actor and subject accounts in canonical order before locking either
	// credential. Reciprocal resets therefore share one lock order.
	ids := []string{actor, account}
	sort.Strings(ids)
	for i, id := range ids {
		if id == "" || i > 0 && id == ids[i-1] {
			continue
		}
		var locked string
		if e = tx.QueryRowContext(ctx, `SELECT discord_id FROM accounts WHERE discord_id=$1 FOR UPDATE`, id).Scan(&locked); e != nil {
			return e
		}
	}
	// Revalidate the exact admin credential after account-lock acquisition.
	// Revocation and expiry racing the request-level check are observed here.
	var actorAccount string
	var actorDevice string
	var actorSessionEpoch, actorAccountEpoch int64
	var actorExpiry time.Time
	var actorRevoked, actorDisabled, actorDeviceRevoked, actorResetPending bool
	var actorHWID string
	e = tx.QueryRowContext(ctx, `SELECT s.account_id,s.device_id,s.epoch,a.epoch,s.expires_at,s.revoked,a.disabled,d.revoked,d.hwid_reset_pending,COALESCE(d.hwid_signal,'') FROM access_sessions s JOIN accounts a ON a.discord_id=s.account_id JOIN devices d ON d.device_id=s.device_id AND d.account_id=s.account_id WHERE s.token_digest=$1 AND a.discord_id=$2 FOR UPDATE OF s,d`, actorDigest, actor).Scan(&actorAccount, &actorDevice, &actorSessionEpoch, &actorAccountEpoch, &actorExpiry, &actorRevoked, &actorDisabled, &actorDeviceRevoked, &actorResetPending, &actorHWID)
	now := p.now()
	if e != nil || actorAccount != actor || actorRevoked || actorDisabled || actorDeviceRevoked || actorResetPending || actorHWID == "" || actorSessionEpoch < 0 || actorSessionEpoch != actorAccountEpoch || actorDevice == "" || !actorExpiry.After(now) {
		return ErrUnauth
	}
	var epoch int64
	var disabled bool
	if e = tx.QueryRowContext(ctx, `SELECT epoch,disabled FROM accounts WHERE discord_id=$1`, account).Scan(&epoch, &disabled); e != nil {
		return e
	}
	if disabled || uint64(epoch) != expectedEpoch || decision.Generation != expectedEpoch || decision.ExpiresAt.IsZero() || !decision.ExpiresAt.After(now) {
		return ErrConflict
	}
	ref, decodeErr := hex.DecodeString(decision.Reference)
	if decodeErr != nil || len(ref) != 16 || hex.EncodeToString(ref) != decision.Reference {
		return ErrForbidden
	}
	var consumed string
	e = tx.QueryRowContext(ctx, `UPDATE support_decisions SET consumed_at=$5
		WHERE reference=$1 AND account_id=$2 AND generation=$3 AND expires_at=$4 AND expires_at>$5
		AND consumed_at IS NULL RETURNING reference`, decision.Reference, account, expectedEpoch, decision.ExpiresAt, now).Scan(&consumed)
	if e != nil {
		return ErrForbidden
	}
	if _, e = tx.ExecContext(ctx, `UPDATE accounts SET epoch=epoch+1 WHERE discord_id=$1 AND epoch=$2 AND NOT disabled`, account, expectedEpoch); e != nil {
		return e
	}
	var device string
	e = tx.QueryRowContext(ctx, `UPDATE devices SET hwid_signal=NULL,hwid_reset_pending=true WHERE account_id=$1 AND NOT revoked AND EXISTS (SELECT 1 FROM accounts WHERE discord_id=$1 AND NOT disabled) RETURNING device_id`, account).Scan(&device)
	if e == sql.ErrNoRows {
		return ErrNotFound
	}
	if e != nil {
		return e
	}
	if e = revokeDeviceTokens(ctx, tx, device); e != nil {
		return e
	}
	// The opaque decision reference is audited alongside the reset so the
	// authorizing support decision is part of the durable audit chain.
	if e = appendAudit(ctx, tx, actor, "device.hwid_reset", "success", "account="+account+";device="+device+";reason="+reason+";decision="+decision.Reference); e != nil {
		return e
	}
	// Audit acquisition can wait behind another transaction even after all
	// identity rows are locked. Recheck both expiries at the commit boundary.
	now = p.now()
	if !actorExpiry.After(now) {
		return ErrUnauth
	}
	if !decision.ExpiresAt.After(now) {
		return ErrConflict
	}
	return tx.Commit()
}

// preauthorizeSupportDecision persists a decision returned by the configured
// verifier. ResetHWID only consumes this row; it never trusts caller-supplied
// decision fields as authorization.
func (p *PostgresStore) preauthorizeSupportDecision(ctx context.Context, account string, decision SupportDecision) error {
	ref, err := hex.DecodeString(decision.Reference)
	if err != nil || len(ref) != 16 || hex.EncodeToString(ref) != decision.Reference || decision.Generation == 0 || !decision.ExpiresAt.After(p.now()) {
		return ErrForbidden
	}
	res, err := p.DB.ExecContext(ctx, `INSERT INTO support_decisions(reference,account_id,generation,expires_at) VALUES($1,$2,$3,$4)
		ON CONFLICT (reference) DO UPDATE SET reference=EXCLUDED.reference
		WHERE support_decisions.consumed_at IS NULL AND support_decisions.account_id=EXCLUDED.account_id
		AND support_decisions.generation=EXCLUDED.generation AND support_decisions.expires_at=EXCLUDED.expires_at`,
		decision.Reference, account, decision.Generation, decision.ExpiresAt)
	if err != nil {
		return ErrForbidden
	}
	if n, err := res.RowsAffected(); err != nil || n != 1 {
		return ErrForbidden
	}
	return nil
}

func (p *PostgresStore) BindHWID(ctx context.Context, d Device, epoch int64) error {
	if len(d.HWIDSignal) != 64 {
		return ErrInvalid
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return e
	}
	var enabled bool
	if e = tx.QueryRowContext(ctx, `SELECT NOT disabled AND epoch=$2 FROM accounts WHERE discord_id=$1 FOR UPDATE`, d.AccountID, epoch).Scan(&enabled); e != nil {
		return e
	}
	if !enabled {
		return ErrForbidden
	}
	res, e := tx.ExecContext(ctx, `UPDATE devices SET hwid_signal=$4,hwid_reset_pending=false WHERE account_id=$1 AND device_id=$2 AND public_key=$3 AND hwid_reset_pending AND hwid_signal IS NULL AND NOT revoked`, d.AccountID, d.ID, d.PublicKey, d.HWIDSignal)
	if e != nil {
		return e
	}
	n, e := res.RowsAffected()
	if e != nil {
		return e
	}
	if n != 1 {
		return ErrConflict
	}
	if e = appendAudit(ctx, tx, d.AccountID, "device.hwid_rebind", "success", "device="+d.ID); e != nil {
		return e
	}
	return tx.Commit()
}
func (p *PostgresStore) RevokeDevice(ctx context.Context, account, actor, reason string) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return e
	}
	var device string
	e = tx.QueryRowContext(ctx, `UPDATE devices SET revoked=true WHERE account_id=$1 AND revoked=false RETURNING device_id`, account).Scan(&device)
	if e == sql.ErrNoRows {
		return ErrNotFound
	}
	if e != nil {
		return e
	}
	if e = revokeDeviceTokens(ctx, tx, device); e != nil {
		return e
	}
	if e = appendAudit(ctx, tx, actor, "device.revoke", "success", "account="+account+";device="+device+";reason="+reason); e != nil {
		return e
	}
	return tx.Commit()
}
func revokeDeviceTokens(ctx context.Context, tx *sql.Tx, device string) error {
	if _, err := tx.ExecContext(ctx, `UPDATE refresh_tokens SET revoked=true WHERE device_id=$1 AND revoked=false`, device); err != nil {
		return err
	}
	_, err := tx.ExecContext(ctx, `UPDATE access_sessions SET revoked=true WHERE device_id=$1 AND revoked=false`, device)
	return err
}
func (p *PostgresStore) DisableAccount(ctx context.Context, account, actor, reason string) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = lockV2(tx, ctx); e != nil {
		return e
	}
	res, e := tx.ExecContext(ctx, `UPDATE accounts SET disabled=true,epoch=epoch+1 WHERE discord_id=$1 AND disabled=false`, account)
	if e != nil {
		return e
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return ErrNotFound
	}
	if _, e = tx.ExecContext(ctx, `UPDATE access_sessions SET revoked=true WHERE account_id=$1 AND revoked=false`, account); e != nil {
		return e
	}
	if _, e = tx.ExecContext(ctx, `UPDATE refresh_tokens SET revoked=true WHERE account_id=$1 AND revoked=false`, account); e != nil {
		return e
	}
	if e = appendAudit(ctx, tx, actor, "account.disable", "success", "account="+account+";reason="+reason); e != nil {
		return e
	}
	return tx.Commit()
}
func appendAudit(ctx context.Context, tx *sql.Tx, actor, action, outcome, details string) error {
	var lock string
	if e := tx.QueryRowContext(ctx, `SELECT pg_advisory_xact_lock(774118204)::text`).Scan(&lock); e != nil {
		return e
	}
	var prev string
	e := tx.QueryRowContext(ctx, `SELECT COALESCE((SELECT event_hash::text FROM audit_events ORDER BY sequence DESC LIMIT 1),(SELECT event_hash FROM audit_checkpoint WHERE singleton),'')`).Scan(&prev)
	if e != nil {
		return e
	}
	rid := RequestIDFromContext(ctx)
	h := sha256.Sum256([]byte(prev + "\x00" + rid + "\x00" + actor + "\x00" + action + "\x00" + outcome + "\x00" + details))
	_, e = tx.ExecContext(ctx, `INSERT INTO audit_events(request_id,actor,action,outcome,details,previous_hash,event_hash) VALUES(NULLIF($1,''),$2,$3,$4,$5,$6,$7)`, rid, actor, action, outcome, details, prev, hex.EncodeToString(h[:]))
	return e
}

// PruneExpired removes at most batch rows per table. Schedule it on a
// maintenance connection, away from request handling.
func (p *PostgresStore) PruneExpired(ctx context.Context, batch int) error {
	if batch < 1 || batch > 1000 {
		return ErrInvalid
	}
	cutoff := p.now()
	for _, query := range []string{
		`DELETE FROM device_challenges WHERE id IN (SELECT id FROM device_challenges WHERE expires_at<=$1 ORDER BY expires_at,id LIMIT $2 FOR UPDATE SKIP LOCKED)`,
		`DELETE FROM access_sessions WHERE token_digest IN (SELECT token_digest FROM access_sessions WHERE expires_at<=$1 ORDER BY expires_at,token_digest LIMIT $2 FOR UPDATE SKIP LOCKED)`,
		`DELETE FROM refresh_tokens WHERE token_digest IN (SELECT token_digest FROM refresh_tokens WHERE expires_at<=$1 ORDER BY expires_at,token_digest LIMIT $2 FOR UPDATE SKIP LOCKED)`,
		`DELETE FROM support_decisions WHERE reference IN (SELECT reference FROM support_decisions WHERE consumed_at IS NULL AND expires_at <= $1 - interval '90 days' ORDER BY expires_at,reference LIMIT $2 FOR UPDATE SKIP LOCKED)`,
	} {
		if _, err := p.DB.ExecContext(ctx, query, cutoff, batch); err != nil {
			return err
		}
	}
	return nil
}

// PruneAudit requires the separate maintenance role. PostgreSQL enforces the
// 90-day minimum and advances the chain checkpoint with the deletion.
func (p *PostgresStore) PruneAudit(ctx context.Context, batch int) (int, error) {
	if batch < 1 || batch > 1000 {
		return 0, ErrInvalid
	}
	var removed int
	err := p.DB.QueryRowContext(ctx, `SELECT public.motchi_prune_audit($1)`, batch).Scan(&removed)
	return removed, err
}
func (p *PostgresStore) AuditTamperCheck(ctx context.Context) error {
	tx, e := p.DB.BeginTx(ctx, &sql.TxOptions{Isolation: sql.LevelRepeatableRead, ReadOnly: true})
	if e != nil {
		return e
	}
	defer tx.Rollback()
	var prev string
	if e = tx.QueryRowContext(ctx, `SELECT COALESCE((SELECT event_hash FROM audit_checkpoint WHERE singleton),'')`).Scan(&prev); e != nil {
		return e
	}
	rows, e := tx.QueryContext(ctx, `SELECT COALESCE(request_id::text,''),actor,action,outcome,details,previous_hash::text,event_hash::text FROM audit_events ORDER BY sequence`)
	if e != nil {
		return e
	}
	defer rows.Close()
	for rows.Next() {
		var rid, actor, action, outcome, details, storedPrev, stored string
		if e = rows.Scan(&rid, &actor, &action, &outcome, &details, &storedPrev, &stored); e != nil {
			return e
		}
		sum := sha256.Sum256([]byte(prev + "\x00" + rid + "\x00" + actor + "\x00" + action + "\x00" + outcome + "\x00" + details))
		if storedPrev != prev || stored != hex.EncodeToString(sum[:]) {
			return ErrConflict
		}
		prev = stored
	}
	return rows.Err()
}

var _ Repository = (*PostgresStore)(nil)
