package service

import (
	"context"
	"crypto/sha256"
	"database/sql"
	_ "embed"
	"encoding/hex"
	"strings"
	"time"
)

//go:embed migrations/001_identity.sql
var identityMigration string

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
	if v > 1 {
		return ErrUnavailable
	}
	if v == 1 {
		return tx.Commit()
	}
	for _, q := range splitSQL(identityMigration) {
		if _, e = tx.ExecContext(ctx, q); e != nil {
			return e
		}
	}
	if _, e = tx.ExecContext(ctx, `INSERT INTO motchi_schema_migrations(version) VALUES(1)`); e != nil {
		return e
	}
	return tx.Commit()
}
func splitSQL(sqlText string) []string {
	var out []string
	start := 0
	quoted := false
	for i := 0; i < len(sqlText); i++ {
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
	var a Account
	e := p.DB.QueryRowContext(ctx, `INSERT INTO accounts(discord_id) VALUES($1) ON CONFLICT(discord_id) DO UPDATE SET discord_id=EXCLUDED.discord_id RETURNING discord_id,disabled,epoch`, id).Scan(&a.ID, &a.Disabled, &a.Epoch)
	a.DiscordID = id
	return a, e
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
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	_, e = tx.ExecContext(ctx, `INSERT INTO devices(device_id,account_id,public_key,hwid_signal,registered_at) VALUES($1,$2,$3,NULLIF($4,''),$5)`, d.ID, d.AccountID, d.PublicKey, d.HWIDSignal, d.RegisteredAt)
	if e != nil {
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
	var revoked bool
	if e = tx.QueryRowContext(ctx, `SELECT revoked FROM devices WHERE device_id=$1 AND account_id=$2 FOR UPDATE`, s.DeviceID, s.AccountID).Scan(&revoked); e != nil || revoked {
		return ErrForbidden
	}
	var n int
	if e = tx.QueryRowContext(ctx, `SELECT count(*) FROM access_sessions WHERE account_id=$1 AND revoked=false AND expires_at>$2`, s.AccountID, p.now()).Scan(&n); e != nil {
		return e
	}
	if n >= cap {
		return ErrCapacity
	}
	if len(old) > 0 {
		var generation int64
		err := tx.QueryRowContext(ctx, `SELECT generation FROM refresh_tokens WHERE token_digest=$1 AND account_id=$2 AND device_id=$3 AND revoked=false AND expires_at>$4 FOR UPDATE`, old, s.AccountID, s.DeviceID, p.now()).Scan(&generation)
		if err != nil || r == nil || r.Generation != generation+1 {
			return ErrUnauth
		}
		res, err := tx.ExecContext(ctx, `UPDATE refresh_tokens SET revoked=true WHERE token_digest=$1 AND revoked=false`, old)
		if err != nil {
			return err
		}
		affected, _ := res.RowsAffected()
		if affected != 1 {
			return ErrUnauth
		}
	}
	_, e = tx.ExecContext(ctx, `INSERT INTO access_sessions(token_digest,account_id,device_id,epoch,expires_at) VALUES($1,$2,$3,$4,$5)`, s.Digest, s.AccountID, s.DeviceID, s.Epoch, s.ExpiresAt)
	if e != nil {
		return e
	}
	if r != nil {
		_, e = tx.ExecContext(ctx, `INSERT INTO refresh_tokens(token_digest,account_id,device_id,generation,expires_at) VALUES($1,$2,$3,$4,$5)`, r.Digest, r.AccountID, r.DeviceID, r.Generation, r.ExpiresAt)
		if e != nil {
			return e
		}
	}
	if e = appendAudit(ctx, tx, s.AccountID, "session.issue", "success", "device="+s.DeviceID); e != nil {
		return e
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
func (p *PostgresStore) ResetHWID(ctx context.Context, account, actor, reason string) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	var device string
	e = tx.QueryRowContext(ctx, `UPDATE devices SET hwid_signal=NULL,hwid_reset_pending=true WHERE account_id=$1 AND revoked=false RETURNING device_id`, account).Scan(&device)
	if e == sql.ErrNoRows {
		return ErrNotFound
	}
	if e != nil {
		return e
	}
	if e = appendAudit(ctx, tx, actor, "device.hwid_reset", "success", "account="+account+";device="+device+";reason="+reason); e != nil {
		return e
	}
	return tx.Commit()
}

func (p *PostgresStore) BindHWID(ctx context.Context, account, signal string) error {
	if len(signal) != 64 {
		return ErrInvalid
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	res, e := tx.ExecContext(ctx, `UPDATE devices SET hwid_signal=$2,hwid_reset_pending=false WHERE account_id=$1 AND hwid_reset_pending=true AND hwid_signal IS NULL AND revoked=false`, account, signal)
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
	if e = appendAudit(ctx, tx, account, "device.hwid_rebind", "success", "account="+account); e != nil {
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
	var device string
	e = tx.QueryRowContext(ctx, `UPDATE devices SET revoked=true WHERE account_id=$1 AND revoked=false RETURNING device_id`, account).Scan(&device)
	if e == sql.ErrNoRows {
		return ErrNotFound
	}
	if e != nil {
		return e
	}
	if _, e = tx.ExecContext(ctx, `UPDATE refresh_tokens SET revoked=true WHERE device_id=$1 AND revoked=false`, device); e != nil {
		return e
	}
	if _, e = tx.ExecContext(ctx, `UPDATE access_sessions SET revoked=true WHERE device_id=$1 AND revoked=false`, device); e != nil {
		return e
	}
	if e = appendAudit(ctx, tx, actor, "device.revoke", "success", "account="+account+";device="+device+";reason="+reason); e != nil {
		return e
	}
	return tx.Commit()
}
func (p *PostgresStore) DisableAccount(ctx context.Context, account, actor, reason string) error {
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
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
	e := tx.QueryRowContext(ctx, `SELECT event_hash FROM audit_events ORDER BY sequence DESC LIMIT 1`).Scan(&prev)
	if e != nil && e != sql.ErrNoRows {
		return e
	}
	rid := requestIDFromContext(ctx)
	h := sha256.Sum256([]byte(prev + "\x00" + rid + "\x00" + actor + "\x00" + action + "\x00" + outcome + "\x00" + details))
	_, e = tx.ExecContext(ctx, `INSERT INTO audit_events(request_id,actor,action,outcome,details,previous_hash,event_hash) VALUES(NULLIF($1,''),$2,$3,$4,$5,$6,$7)`, rid, actor, action, outcome, details, prev, hex.EncodeToString(h[:]))
	return e
}
func (p *PostgresStore) AuditEvent(ctx context.Context, actor, action, outcome, details string) error {
	if len(actor) > 64 || len(action) > 64 || len(outcome) > 32 || len(details) > 512 {
		return ErrInvalid
	}
	tx, e := p.DB.BeginTx(ctx, nil)
	if e != nil {
		return e
	}
	defer tx.Rollback()
	if e = appendAudit(ctx, tx, actor, action, outcome, details); e != nil {
		return e
	}
	return tx.Commit()
}
func (p *PostgresStore) AuditTamperCheck(ctx context.Context) error {
	rows, e := p.DB.QueryContext(ctx, `SELECT COALESCE(request_id,''),actor,action,outcome,details,previous_hash,event_hash FROM audit_events ORDER BY sequence`)
	if e != nil {
		return e
	}
	defer rows.Close()
	prev := ""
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
