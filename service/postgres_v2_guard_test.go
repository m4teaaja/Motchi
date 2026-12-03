package service

import (
	"context"
	"database/sql"
	"database/sql/driver"
	"errors"
	"io"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestPostgresV2GuardReleasesSharedLockOnCallbackExit(t *testing.T) {
	callbackErr := errors.New("callback failed")
	for _, test := range []struct {
		name  string
		visit func() error
	}{
		{name: "error", visit: func() error { return callbackErr }},
		{name: "panic", visit: func() error { panic(callbackErr) }},
	} {
		t.Run(test.name, func(t *testing.T) {
			session := &guardSession{}
			db := sql.OpenDB(guardSessionConnector{session: session})
			defer db.Close()
			store := &PostgresV2Store{DB: db}
			store.ready.Store(true)
			digest := [32]byte{1}

			if test.name == "panic" {
				defer func() {
					if recovered := recover(); !errors.Is(asError(recovered), callbackErr) {
						t.Fatalf("GuardV2 panic changed: got %v", recovered)
					}
					if session.isLocked() {
						t.Fatal("GuardV2 left the shared session lock held after panic")
					}
				}()
				_ = store.GuardV2(context.Background(), digest, func(*V2Account, time.Time) error { return test.visit() })
				t.Fatal("GuardV2 swallowed callback panic")
				return
			}

			if err := store.GuardV2(context.Background(), digest, func(*V2Account, time.Time) error { return test.visit() }); !errors.Is(err, callbackErr) {
				t.Fatalf("GuardV2 callback error changed: %v", err)
			}
			if session.isLocked() {
				t.Fatal("GuardV2 left the shared session lock held after callback error")
			}
		})
	}
}

func TestPostgresV2GuardUnlockFailureClosesAdmissionAndDiscardsSession(t *testing.T) {
	session := &guardSession{unlockErr: errors.New("connection interrupted")}
	db := sql.OpenDB(guardSessionConnector{session: session})
	defer db.Close()
	store := &PostgresV2Store{DB: db}
	store.ready.Store(true)

	if err := store.GuardV2(context.Background(), [32]byte{1}, func(*V2Account, time.Time) error { return nil }); err != nil {
		t.Fatalf("callback result changed by deferred unlock failure: %v", err)
	}
	if store.Ready(context.Background()) {
		t.Fatal("GuardV2 did not close admission after unlock failure")
	}
	session.mu.Lock()
	closed := session.closed
	locked := session.locked
	session.mu.Unlock()
	if closed == 0 || locked {
		t.Fatalf("ambiguous session was not discarded: close count=%d, lock held=%t", closed, locked)
	}
}

func TestPostgresV2GuardAcquisitionErrorDiscardsPossiblyLockedSession(t *testing.T) {
	session := &guardSession{acquireErr: errors.New("canceled after lock grant")}
	db := sql.OpenDB(guardSessionConnector{session: session})
	defer db.Close()
	store := &PostgresV2Store{DB: db}
	store.ready.Store(true)
	callbackCalled := false

	if err := store.GuardV2(context.Background(), [32]byte{1}, func(*V2Account, time.Time) error {
		callbackCalled = true
		return nil
	}); !errors.Is(err, ErrUnavailable) {
		t.Fatalf("GuardV2 acquisition error changed: %v", err)
	}
	if callbackCalled {
		t.Fatal("GuardV2 invoked callback after advisory-lock acquisition error")
	}
	session.mu.Lock()
	closed := session.closed
	locked := session.locked
	session.mu.Unlock()
	if closed == 0 || locked {
		t.Fatalf("possibly locked session was not discarded: close count=%d, lock held=%t", closed, locked)
	}
}

func asError(value any) error {
	if err, ok := value.(error); ok {
		return err
	}
	return nil
}

type guardSession struct {
	mu         sync.Mutex
	locked     bool
	closed     int
	acquireErr error
	unlockErr  error
}

func (s *guardSession) isLocked() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.locked
}

type guardSessionConnector struct{ session *guardSession }

func (c guardSessionConnector) Connect(context.Context) (driver.Conn, error) {
	return &guardSessionConn{session: c.session}, nil
}
func (c guardSessionConnector) Driver() driver.Driver { return guardSessionDriver{session: c.session} }

type guardSessionDriver struct{ session *guardSession }

func (d guardSessionDriver) Open(string) (driver.Conn, error) {
	return &guardSessionConn{session: d.session}, nil
}

type guardSessionConn struct{ session *guardSession }

func (c *guardSessionConn) Prepare(string) (driver.Stmt, error) {
	return nil, errors.New("unexpected prepare")
}
func (c *guardSessionConn) Close() error {
	c.session.mu.Lock()
	defer c.session.mu.Unlock()
	c.session.locked = false // closing the physical session releases PostgreSQL locks
	c.session.closed++
	return nil
}
func (c *guardSessionConn) Begin() (driver.Tx, error) { return &guardSessionTx{}, nil }
func (c *guardSessionConn) BeginTx(context.Context, driver.TxOptions) (driver.Tx, error) {
	return &guardSessionTx{}, nil
}
func (c *guardSessionConn) ExecContext(_ context.Context, query string, _ []driver.NamedValue) (driver.Result, error) {
	if strings.Contains(query, "pg_advisory_lock_shared") {
		c.session.mu.Lock()
		defer c.session.mu.Unlock()
		c.session.locked = true
		if c.session.acquireErr != nil {
			return nil, c.session.acquireErr
		}
		return driver.RowsAffected(1), nil
	}
	return nil, errors.New("unexpected exec")
}
func (c *guardSessionConn) QueryContext(_ context.Context, query string, _ []driver.NamedValue) (driver.Rows, error) {
	if strings.Contains(query, "pg_advisory_unlock_shared") {
		c.session.mu.Lock()
		defer c.session.mu.Unlock()
		if c.session.unlockErr != nil {
			return nil, c.session.unlockErr
		}
		wasLocked := c.session.locked
		c.session.locked = false
		return &guardSessionRows{columns: []string{"unlocked"}, values: []driver.Value{wasLocked}}, nil
	}
	if strings.Contains(query, "SELECT accepted_at,reconciled") {
		return &guardSessionRows{columns: []string{"accepted_at", "reconciled"}, values: []driver.Value{time.Now().UTC(), true}}, nil
	}
	if strings.Contains(query, "FROM public.v2_tokens") || strings.Contains(query, "FROM public.v2_token_tombstones") {
		return &guardSessionRows{columns: []string{"account_id"}}, nil
	}
	return nil, errors.New("unexpected query")
}

type guardSessionRows struct {
	columns []string
	values  []driver.Value
	done    bool
}

func (r guardSessionRows) Columns() []string { return r.columns }
func (r guardSessionRows) Close() error      { return nil }
func (r *guardSessionRows) Next(dest []driver.Value) error {
	if r.done || len(r.values) == 0 {
		return io.EOF
	}
	copy(dest, r.values)
	r.done = true
	return nil
}

type guardSessionTx struct{}

func (guardSessionTx) Commit() error   { return nil }
func (guardSessionTx) Rollback() error { return nil }
