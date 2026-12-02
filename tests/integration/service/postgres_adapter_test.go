package service_test

import (
	"context"
	"database/sql"
	"database/sql/driver"
	"errors"
	"fmt"
	"io"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// A database/sql script checks adapter ordering and parameter binding without
// claiming that the PostgreSQL engine executed these statements.
type sqlStep struct {
	query string
	args  int
	row   []driver.Value
	check func([]driver.NamedValue) error
}

type sqlScript struct {
	steps   []sqlStep
	commits int
}

func (s *sqlScript) run(query string, args []driver.NamedValue) (sqlStep, error) {
	if len(s.steps) == 0 {
		return sqlStep{}, fmt.Errorf("unexpected extra SQL operation")
	}
	step := s.steps[0]
	if !strings.Contains(query, step.query) || len(args) != step.args {
		return sqlStep{}, fmt.Errorf("expected SQL step %q with %d args, got %q with %d", step.query, step.args, query, len(args))
	}
	if step.check != nil {
		if err := step.check(args); err != nil {
			return sqlStep{}, err
		}
	}
	s.steps = s.steps[1:]
	return step, nil
}

func (s *sqlScript) Connect(context.Context) (driver.Conn, error) { return s, nil }
func (s *sqlScript) Driver() driver.Driver                        { return s }
func (s *sqlScript) Open(string) (driver.Conn, error)             { return s, nil }
func (s *sqlScript) Close() error                                 { return nil }
func (s *sqlScript) Prepare(string) (driver.Stmt, error) {
	return nil, errors.New("unexpected prepare")
}
func (s *sqlScript) Begin() (driver.Tx, error) { return s, nil }
func (s *sqlScript) Commit() error             { s.commits++; return nil }
func (s *sqlScript) Rollback() error           { return nil }
func (s *sqlScript) QueryContext(_ context.Context, q string, args []driver.NamedValue) (driver.Rows, error) {
	step, err := s.run(q, args)
	if err != nil {
		return nil, err
	}
	return &sqlRow{values: step.row, columns: make([]string, len(step.row))}, nil
}
func (s *sqlScript) ExecContext(_ context.Context, q string, args []driver.NamedValue) (driver.Result, error) {
	_, err := s.run(q, args)
	return driver.RowsAffected(1), err
}

type sqlRow struct {
	values  []driver.Value
	columns []string
}

func (r *sqlRow) Columns() []string { return r.columns }
func (r *sqlRow) Close() error      { return nil }
func (r *sqlRow) Next(dest []driver.Value) error {
	if r.values == nil {
		return io.EOF
	}
	copy(dest, r.values)
	r.values = nil
	return nil
}

func TestPostgresIssueRetiresOccupiedRefreshSlotBeforeInsert(t *testing.T) {
	c := &clock{now: time.Unix(1000, 0)}
	script := &sqlScript{steps: []sqlStep{
		{query: "SELECT epoch,disabled", args: 1, row: []driver.Value{int64(1), false}},
		{query: "NOT hwid_reset_pending", args: 2, row: []driver.Value{true}},
		{query: "SELECT count(*) FROM access_sessions", args: 2, row: []driver.Value{int64(0)}},
		{query: "SELECT token_digest,generation,expires_at FROM refresh_tokens", args: 2, row: []driver.Value{make([]byte, 32), int64(4), c.Now().Add(-time.Second)}},
		{query: "UPDATE refresh_tokens SET revoked=true WHERE account_id", args: 2},
		{query: "INSERT INTO access_sessions", args: 5},
		{query: "INSERT INTO refresh_tokens", args: 5, check: func(args []driver.NamedValue) error {
			if args[3].Value != int64(5) {
				return errors.New("replacement did not advance the stored generation")
			}
			return nil
		}},
		{query: "pg_advisory_xact_lock(774118204)", row: []driver.Value{""}},
		{query: "FROM audit_checkpoint", row: []driver.Value{""}},
		{query: "INSERT INTO audit_events", args: 7},
	}}
	db := sql.OpenDB(script)
	defer db.Close()
	store := svc.PostgresStore{DB: db, Clock: c}
	session := svc.Session{Digest: make([]byte, 32), AccountID: "fixture", DeviceID: "device", Epoch: 1, ExpiresAt: c.Now().Add(time.Minute)}
	refresh := svc.Refresh{Digest: make([]byte, 32), AccountID: session.AccountID, DeviceID: session.DeviceID, Generation: 1, ExpiresAt: c.Now().Add(time.Hour)}
	if err := store.Issue(t.Context(), session, &refresh, nil, 3); err != nil {
		t.Fatal(err)
	}
	if len(script.steps) != 0 || script.commits != 1 {
		t.Fatal("replacement and audit did not complete in one transaction")
	}
}

func TestPostgresResetHWIDRevalidatesActorSessionAndSubjectGenerationInTransaction(t *testing.T) {
	c := &clock{now: time.Unix(1000, 0)}
	actorQuery := "SELECT s.account_id,s.device_id,s.epoch,a.epoch,s.expires_at,s.revoked,a.disabled,d.revoked,d.hwid_reset_pending,COALESCE(d.hwid_signal,'') FROM access_sessions s JOIN accounts a ON a.discord_id=s.account_id JOIN devices d ON d.device_id=s.device_id AND d.account_id=s.account_id WHERE s.token_digest=$1 AND a.discord_id=$2 FOR UPDATE OF s,d"
	accountLocks := []sqlStep{
		{query: "pg_advisory_xact_lock($1)::text", args: 1, row: []driver.Value{""}, check: func(a []driver.NamedValue) error {
			if a[0].Value != int64(774118206) {
				return errors.New("identity mutation did not take the V2 serialization lock")
			}
			return nil
		}},
		{query: "SELECT discord_id FROM accounts WHERE discord_id=$1 FOR UPDATE", args: 1, row: []driver.Value{"admin"}, check: func(a []driver.NamedValue) error {
			if a[0].Value != "admin" {
				return errors.New("account locks were not ordered by ID")
			}
			return nil
		}},
		{query: "SELECT discord_id FROM accounts WHERE discord_id=$1 FOR UPDATE", args: 1, row: []driver.Value{"subject"}, check: func(a []driver.NamedValue) error {
			if a[0].Value != "subject" {
				return errors.New("account locks were not ordered by ID")
			}
			return nil
		}},
	}
	t.Run("actor-revoked", func(t *testing.T) {
		steps := append([]sqlStep(nil), accountLocks...)
		steps = append(steps, sqlStep{query: actorQuery, args: 2,
			row: []driver.Value{"admin", "admin-device", int64(1), int64(1), c.Now().Add(time.Minute), true, false, false, false, "signal"},
			check: func(args []driver.NamedValue) error {
				if string(args[0].Value.([]byte)) != strings.Repeat("d", 32) || args[1].Value != "admin" {
					return errors.New("actor credential was not bound into the locking query")
				}
				return nil
			}})
		script := &sqlScript{steps: steps}
		db := sql.OpenDB(script)
		defer db.Close()
		store := svc.PostgresStore{DB: db, Clock: c}
		err := store.ResetHWID(t.Context(), "subject", "admin", "approved support request", 2,
			svc.SupportDecision{Reference: strings.Repeat("a", 32), Generation: 2, ExpiresAt: c.Now().Add(time.Minute)}, []byte(strings.Repeat("d", 32)))
		if !errors.Is(err, svc.ErrUnauth) || len(script.steps) != 0 || script.commits != 0 {
			t.Fatalf("revoked actor transaction error=%v remaining=%d commits=%d", err, len(script.steps), script.commits)
		}
	})
	t.Run("subject-generation-changed", func(t *testing.T) {
		steps := append([]sqlStep(nil), accountLocks...)
		steps = append(steps, sqlStep{query: actorQuery, args: 2,
			row: []driver.Value{"admin", "admin-device", int64(1), int64(1), c.Now().Add(time.Minute), false, false, false, false, "signal"}},
		)
		steps = append(steps, sqlStep{query: "SELECT epoch,disabled FROM accounts WHERE discord_id=$1", args: 1,
			row: []driver.Value{int64(3), false}})
		script := &sqlScript{steps: steps}
		db := sql.OpenDB(script)
		defer db.Close()
		store := svc.PostgresStore{DB: db, Clock: c}
		err := store.ResetHWID(t.Context(), "subject", "admin", "approved support request", 2,
			svc.SupportDecision{Reference: strings.Repeat("a", 32), Generation: 2, ExpiresAt: c.Now().Add(time.Minute)}, []byte(strings.Repeat("d", 32)))
		if !errors.Is(err, svc.ErrConflict) || len(script.steps) != 0 || script.commits != 0 {
			t.Fatalf("stale subject generation transaction error=%v remaining=%d commits=%d", err, len(script.steps), script.commits)
		}
	})
	t.Run("actor-expiry-rechecked-after-account-locks", func(t *testing.T) {
		steps := append([]sqlStep(nil), accountLocks...)
		steps[2].check = func([]driver.NamedValue) error { c.now = c.Now().Add(2 * time.Minute); return nil }
		steps = append(steps, sqlStep{query: actorQuery, args: 2,
			row: []driver.Value{"admin", "admin-device", int64(1), int64(1), time.Unix(1060, 0), false, false, false, false, "signal"}})
		script := &sqlScript{steps: steps}
		db := sql.OpenDB(script)
		defer db.Close()
		store := svc.PostgresStore{DB: db, Clock: c}
		err := store.ResetHWID(t.Context(), "subject", "admin", "approved support request", 2,
			svc.SupportDecision{Reference: strings.Repeat("a", 32), Generation: 2, ExpiresAt: time.Unix(2000, 0)}, []byte(strings.Repeat("d", 32)))
		if !errors.Is(err, svc.ErrUnauth) || len(script.steps) != 0 || script.commits != 0 {
			t.Fatalf("expired actor accepted after lock wait: err=%v remaining=%d commits=%d", err, len(script.steps), script.commits)
		}
	})
	t.Run("support-decision-expiry-rechecked-after-account-locks", func(t *testing.T) {
		c.now = time.Unix(1000, 0)
		steps := append([]sqlStep(nil), accountLocks...)
		steps[2].check = func([]driver.NamedValue) error { c.now = c.Now().Add(2 * time.Minute); return nil }
		steps = append(steps,
			sqlStep{query: actorQuery, args: 2,
				row: []driver.Value{"admin", "admin-device", int64(1), int64(1), time.Unix(5000, 0), false, false, false, false, "signal"}},
			sqlStep{query: "SELECT epoch,disabled FROM accounts WHERE discord_id=$1", args: 1, row: []driver.Value{int64(2), false}},
		)
		script := &sqlScript{steps: steps}
		db := sql.OpenDB(script)
		defer db.Close()
		store := svc.PostgresStore{DB: db, Clock: c}
		err := store.ResetHWID(t.Context(), "subject", "admin", "approved support request", 2,
			svc.SupportDecision{Reference: strings.Repeat("a", 32), Generation: 2, ExpiresAt: time.Unix(1060, 0)}, []byte(strings.Repeat("d", 32)))
		if !errors.Is(err, svc.ErrConflict) || len(script.steps) != 0 || script.commits != 0 {
			t.Fatalf("expired support decision accepted after lock wait: err=%v remaining=%d commits=%d", err, len(script.steps), script.commits)
		}
	})
	t.Run("caller-built-decision-is-not-authorized", func(t *testing.T) {
		steps := append([]sqlStep(nil), accountLocks...)
		steps = append(steps,
			sqlStep{query: actorQuery, args: 2,
				row: []driver.Value{"admin", "admin-device", int64(1), int64(1), c.Now().Add(time.Hour), false, false, false, false, "signal"}},
			sqlStep{query: "SELECT epoch,disabled FROM accounts WHERE discord_id=$1", args: 1, row: []driver.Value{int64(2), false}},
			sqlStep{query: "UPDATE support_decisions SET consumed_at", args: 5},
		)
		script := &sqlScript{steps: steps}
		db := sql.OpenDB(script)
		defer db.Close()
		store := svc.PostgresStore{DB: db, Clock: c}
		err := store.ResetHWID(t.Context(), "subject", "admin", "approved support request", 2,
			svc.SupportDecision{Reference: strings.Repeat("a", 32), Generation: 2, ExpiresAt: c.Now().Add(time.Hour)}, []byte(strings.Repeat("d", 32)))
		if !errors.Is(err, svc.ErrForbidden) || len(script.steps) != 0 || script.commits != 0 {
			t.Fatalf("caller-built decision authorized reset: err=%v remaining=%d commits=%d", err, len(script.steps), script.commits)
		}
	})
}

func TestPostgresRetentionUsesBoundedBatchesAndSeparateAuditOperation(t *testing.T) {
	c := &clock{now: time.Unix(2000, 0)}
	checkBatch := func(args []driver.NamedValue) error {
		if args[0].Value != c.Now() || args[1].Value != int64(1000) {
			return errors.New("expiration operation lost its fake cutoff or bounded batch")
		}
		return nil
	}
	script := &sqlScript{steps: []sqlStep{
		{query: "DELETE FROM device_challenges WHERE id IN (SELECT id FROM device_challenges WHERE expires_at<=$1 ORDER BY expires_at,id LIMIT $2 FOR UPDATE SKIP LOCKED)", args: 2, check: checkBatch},
		{query: "DELETE FROM access_sessions WHERE token_digest IN (SELECT token_digest FROM access_sessions WHERE expires_at<=$1 ORDER BY expires_at,token_digest LIMIT $2 FOR UPDATE SKIP LOCKED)", args: 2, check: checkBatch},
		{query: "DELETE FROM refresh_tokens WHERE token_digest IN (SELECT token_digest FROM refresh_tokens WHERE expires_at<=$1 ORDER BY expires_at,token_digest LIMIT $2 FOR UPDATE SKIP LOCKED)", args: 2, check: checkBatch},
		{query: "DELETE FROM support_decisions WHERE reference IN (SELECT reference FROM support_decisions WHERE consumed_at IS NULL AND expires_at <= $1 - interval '90 days' ORDER BY expires_at,reference LIMIT $2 FOR UPDATE SKIP LOCKED)", args: 2, check: checkBatch},
		{query: "SELECT public.motchi_prune_audit($1)", args: 1, row: []driver.Value{int64(3)}},
	}}
	db := sql.OpenDB(script)
	defer db.Close()
	store := svc.PostgresStore{DB: db, Clock: c}
	if err := store.PruneExpired(t.Context(), 1001); err != svc.ErrInvalid {
		t.Fatalf("oversized expired row batch: %v", err)
	}
	if _, err := store.PruneAudit(t.Context(), 0); err != svc.ErrInvalid {
		t.Fatalf("empty audit batch: %v", err)
	}
	if err := store.PruneExpired(t.Context(), 1000); err != nil {
		t.Fatal(err)
	}
	if removed, err := store.PruneAudit(t.Context(), 3); err != nil || removed != 3 || len(script.steps) != 0 {
		t.Fatalf("audit maintenance result rows=%d error=%v", removed, err)
	}
}

func TestPostgresV2AuditAndSupportDecisionMigrationsRunAfterLegacySchema(t *testing.T) {
	script := &sqlScript{steps: []sqlStep{
		{query: "CREATE TABLE IF NOT EXISTS motchi_schema_migrations"},
		{query: "SELECT pg_advisory_xact_lock(774118203)", row: []driver.Value{""}},
		{query: "MAX(version)", row: []driver.Value{int64(2)}},
		{query: "CREATE TABLE public.v2_audit_checkpoint"},
		{query: "INSERT INTO public.v2_audit_checkpoint"},
		{query: "CREATE TABLE public.v2_audit_events"},
		{query: "CREATE TRIGGER motchi_v2_audit_immutable"},
		{query: "CREATE FUNCTION public.motchi_prune_v2_audit"},
		{query: "REVOKE ALL ON FUNCTION public.motchi_prune_v2_audit"},
		{query: "INSERT INTO motchi_schema_migrations", args: 1, check: func(a []driver.NamedValue) error {
			if a[0].Value != int64(3) {
				return errors.New("unexpected migration version")
			}
			return nil
		}},
		{query: "CREATE TABLE public.support_decisions"},
		{query: "CREATE INDEX support_decisions_expiry"},
		{query: "INSERT INTO motchi_schema_migrations", args: 1, check: func(a []driver.NamedValue) error {
			if a[0].Value != int64(4) {
				return errors.New("unexpected support decision migration version")
			}
			return nil
		}},
		{query: "ALTER TABLE public.support_decisions ALTER COLUMN consumed_at DROP DEFAULT, ALTER COLUMN consumed_at DROP NOT NULL"},
		{query: "UPDATE public.support_decisions SET consumed_at=NULL"},
		{query: "DROP INDEX public.support_decisions_expiry"},
		{query: "CREATE INDEX support_decisions_expiry ON public.support_decisions(expires_at, reference) WHERE consumed_at IS NULL"},
		{query: "INSERT INTO motchi_schema_migrations", args: 1, check: func(a []driver.NamedValue) error {
			if a[0].Value != int64(5) {
				return errors.New("unexpected support decision state migration version")
			}
			return nil
		}},
		{query: "ALTER TABLE public.v2_audit_checkpoint", args: 0},
		{query: "existing audit prefix cannot be reconstructed", args: 0},
		{query: "v2_audit_checkpoint_prefix_order", args: 0},
		{query: "CREATE OR REPLACE FUNCTION public.motchi_prune_v2_audit", args: 0},
		{query: "REVOKE ALL ON FUNCTION public.motchi_prune_v2_audit", args: 0},
		{query: "ALTER TABLE public.accounts", args: 0},
		{query: "CREATE TABLE public.v2_accounts", args: 0},
		{query: "CREATE TABLE public.v2_tokens", args: 0},
		{query: "CREATE INDEX v2_tokens_expiry", args: 0},
		{query: "CREATE TABLE public.v2_token_tombstones", args: 0},
		{query: "CREATE INDEX v2_token_tombstones_account", args: 0},
		{query: "CREATE TABLE public.v2_discord_claims", args: 0},
		{query: "CREATE UNIQUE INDEX v2_discord_claim_start", args: 0},
		{query: "CREATE UNIQUE INDEX v2_discord_claim_browser", args: 0},
		{query: "CREATE INDEX v2_discord_claim_expiry", args: 0},
		{query: "CREATE TABLE public.v2_service_state", args: 0},
		{query: "INSERT INTO public.v2_service_state", args: 0},
		{query: "INSERT INTO motchi_schema_migrations", args: 1, check: func(a []driver.NamedValue) error {
			if a[0].Value != int64(6) {
				return errors.New("unexpected durable V2 migration version")
			}
			return nil
		}},
	}}
	db := sql.OpenDB(script)
	defer db.Close()
	store := svc.PostgresStore{DB: db}
	if err := store.Migrate(t.Context()); err != nil {
		t.Fatal(err)
	}
	if script.commits != 1 || len(script.steps) != 0 {
		t.Fatal("V2 audit and support decision schemas were not applied atomically")
	}
}
