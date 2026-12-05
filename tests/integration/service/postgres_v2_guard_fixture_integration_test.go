package service_test

import (
	"context"
	"database/sql"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// v2GuardFixture is a durable primary database, a protected checkpoint and a
// file denial journal wired into a PostgresV2Store. The caller-code guard tests
// use it to stage denials inside UpdateV2 and UpdateDiscord callbacks and then
// restart the repository against the same journal and primary database.
type v2GuardFixture struct {
	t            *testing.T
	ctx          context.Context
	primaryDB    *sql.DB
	runtimeDB    *sql.DB
	pin          string
	journalPath  string
	checkpoint   *svc.PostgresCheckpointStore
	journal      *svc.FileDenialJournal
	store        *svc.PostgresV2Store
	openJournals []*svc.FileDenialJournal
}

// newV2GuardFixture starts the primary and checkpoint clusters, migrates them,
// binds the signed QA inventory pin and returns a ready repository. It skips
// unless MOTCHI_PG_TEST_BIN points at the verified PostgreSQL 17.12 bin.
func newV2GuardFixture(t *testing.T) *v2GuardFixture {
	t.Helper()
	binDir := os.Getenv("MOTCHI_PG_TEST_BIN")
	if binDir == "" {
		t.Skip("set MOTCHI_PG_TEST_BIN to the verified PostgreSQL 17.12 QA bin directory")
	}
	version, err := exec.Command(filepath.Join(binDir, "postgres.exe"), "--version").CombinedOutput()
	if err != nil || !strings.Contains(string(version), "17.12") {
		t.Fatal("MOTCHI_PG_TEST_BIN is not the verified PostgreSQL 17.12 engine")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Minute)
	t.Cleanup(cancel)
	caPath, certPath, keyPath := makePGCertificate(t)
	primary := startPGCluster(t, ctx, binDir, filepath.Join(t.TempDir(), "primary"), caPath, certPath, keyPath)
	checkpoint := startPGCluster(t, ctx, binDir, filepath.Join(t.TempDir(), "checkpoint"), caPath, certPath, keyPath)
	primaryDB := openPGDatabase(t, ctx, primary.endpoint(caPath, "postgres", "postgres"))
	checkpointAdmin := openPGDatabase(t, ctx, checkpoint.endpoint(caPath, "postgres", "postgres"))
	mustExecPG := func(db *sql.DB, label, statement string) {
		t.Helper()
		if _, err := db.ExecContext(ctx, statement); err != nil {
			t.Fatalf("%s: %v", label, err)
		}
	}
	mustExecPG(checkpointAdmin, "create checkpoint owner role", `CREATE ROLE motchi_checkpoint_owner NOLOGIN`)
	mustExecPG(checkpointAdmin, "create checkpoint runtime role", `CREATE ROLE motchi_checkpoint_runtime LOGIN PASSWORD '`+checkpoint.runtimePassword+`'`)
	mustExecPG(checkpointAdmin, "grant temporary migration membership", `GRANT motchi_checkpoint_owner TO postgres`)
	mustExecPG(checkpointAdmin, "grant checkpoint schema creation", `GRANT CREATE ON DATABASE postgres TO motchi_checkpoint_owner`)
	if err := (&svc.PostgresStore{DB: primaryDB}).Migrate(ctx); err != nil {
		t.Fatalf("primary migration failed: %v", err)
	}
	mustExecPG(primaryDB, "create primary runtime role", `CREATE ROLE motchi_primary_runtime LOGIN PASSWORD '`+primary.runtimePassword+`'`)
	primaryRuntimeGrants := []string{
		`GRANT USAGE ON SCHEMA public TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE ON public.accounts,public.devices,public.support_decisions TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE,DELETE ON public.v2_accounts,public.v2_tokens,public.v2_token_tombstones,public.v2_discord_claims TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT ON public.v2_audit_events TO motchi_primary_runtime`,
		`GRANT SELECT,UPDATE ON public.v2_audit_checkpoint,public.v2_service_state TO motchi_primary_runtime`,
	}
	for _, grant := range primaryRuntimeGrants {
		mustExecPG(primaryDB, "grant primary runtime privileges", grant)
	}
	checkpointAdminStore, err := svc.NewPostgresCheckpointStore(checkpointAdmin)
	if err != nil || checkpointAdminStore.Migrate(ctx) != nil {
		t.Fatal("checkpoint migration failed")
	}
	checkpointRuntimeDB := openPGDatabase(t, ctx, checkpoint.endpoint(caPath, "postgres", "motchi_checkpoint_runtime"))
	checkpointStore, err := svc.NewPostgresCheckpointStore(checkpointRuntimeDB)
	if err != nil {
		t.Fatal("create runtime checkpoint store")
	}
	f := &v2GuardFixture{
		t:           t,
		ctx:         ctx,
		primaryDB:   primaryDB,
		runtimeDB:   openPGDatabase(t, ctx, primary.endpoint(caPath, "postgres", "motchi_primary_runtime")),
		journalPath: filepath.Join(t.TempDir(), "denial.journal"),
		checkpoint:  checkpointStore,
	}
	createGenesisJournal(t, f.journalPath)
	journal, err := svc.OpenDenialJournal(f.journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("open protected denial journal")
	}
	f.journal = journal
	f.openJournals = []*svc.FileDenialJournal{journal}
	t.Cleanup(func() {
		for _, current := range f.openJournals {
			_ = current.Close()
		}
	})
	store, err := svc.NewPostgresV2Store(f.runtimeDB, checkpointStore, journal)
	if err != nil {
		t.Fatal("create durable V2 repository")
	}
	f.store = store
	fixtureNow := time.Now().UTC().Truncate(time.Second)
	dir, pin, _, host, root, _ := makeInventoryFixtureAt(t, fixtureNow)
	f.pin = pin
	inputs, loadedHost, loadedRoot, err := svc.LoadPinnedReleaseInventory(dir, pin, "test")
	if err != nil || loadedHost != host || loadedRoot != root || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil {
		t.Fatal("durable V2 repository did not initialize against the pinned QA inventory")
	}
	inventory, err := svc.NewSignedInventory(host, root, func() time.Time { return fixtureNow }, store)
	if err != nil {
		t.Fatalf("create signed QA inventory verifier: %v", err)
	}
	if err := inventory.Activate(ctx, inputs); err != nil {
		t.Fatalf("signed QA inventory activation failed: %v", err)
	}
	if err := store.AcceptInventoryPin(ctx); err != nil {
		t.Fatalf("bind signed QA inventory pin: %v", err)
	}
	return f
}

// restart closes the denial journal, reopens it against the protected
// checkpoint and rebuilds the repository. It requires the staged denials to be
// reconciled and admission to be open again.
func (f *v2GuardFixture) restart(label string) {
	f.t.Helper()
	if err := f.journal.Close(); err != nil {
		f.t.Fatalf("%s: close journal before recovery: %v", label, err)
	}
	journal, err := svc.OpenDenialJournal(f.journalPath, 32, f.checkpoint)
	if err != nil {
		f.t.Fatalf("%s: reopen denial journal: %v", label, err)
	}
	f.journal = journal
	f.openJournals = append(f.openJournals, journal)
	store, err := svc.NewPostgresV2Store(f.runtimeDB, f.checkpoint, journal)
	if err != nil || store.RequireInventoryPin(f.pin) != nil || store.Initialize(f.ctx) != nil || !store.Ready(f.ctx) {
		f.t.Fatalf("%s: restart did not reconcile the staged denial", label)
	}
	f.store = store
}

// stagedDenial requires the denial journal to hold exactly one entry, with a
// nonzero event ID and the complete payload of want. It returns that entry.
func (f *v2GuardFixture) stagedDenial(label string, want svc.DiscordAudit) svc.AuditEvent {
	f.t.Helper()
	entries, err := f.journal.EntriesContext(f.ctx)
	if err != nil {
		f.t.Fatalf("%s: read denial journal: %v", label, err)
	}
	if len(entries) != 1 {
		f.t.Fatalf("%s: denial journal holds %d entries, want exactly 1: entries=%+v", label, len(entries), entries)
	}
	if entries[0].ID == 0 {
		f.t.Fatalf("%s: journaled denial has event ID 0", label)
	}
	requireSameAudit(f.t, label+": journal payload", entries[0].DiscordAudit, want)
	return entries[0]
}

// primaryRows returns every primary audit row for action. Each row is decoded
// from PostgreSQL and its stored event_id must equal the ID inside the body.
func (f *v2GuardFixture) primaryRows(label, action string) []svc.AuditEvent {
	f.t.Helper()
	rows, err := f.primaryDB.QueryContext(f.ctx, `SELECT event_id,event_body FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1 ORDER BY sequence`, action)
	if err != nil {
		f.t.Fatalf("%s: query primary audit %q: %v", label, action, err)
	}
	defer rows.Close()
	var events []svc.AuditEvent
	for rows.Next() {
		var eventID int64
		var body []byte
		if err := rows.Scan(&eventID, &body); err != nil {
			f.t.Fatalf("%s: scan primary audit %q: %v", label, action, err)
		}
		var event svc.AuditEvent
		if err := json.Unmarshal(body, &event); err != nil {
			f.t.Fatalf("%s: decode primary audit body %q: %v", label, action, err)
		}
		if int64(event.ID) != eventID {
			f.t.Fatalf("%s: primary row event_id=%d but body ID=%d", label, eventID, event.ID)
		}
		events = append(events, event)
	}
	if err := rows.Err(); err != nil {
		f.t.Fatalf("%s: read primary audit %q: %v", label, action, err)
	}
	return events
}

// primaryAuditCount counts primary audit rows whose body action matches.
func (f *v2GuardFixture) primaryAuditCount(label, action string) int {
	f.t.Helper()
	var count int
	if err := f.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, action).Scan(&count); err != nil {
		f.t.Fatalf("%s: count primary audit %q: %v", label, action, err)
	}
	return count
}

// requireSameAudit compares every DiscordAudit field. The timestamp is compared
// by instant and the remaining fields, including Release and Decision, by value.
func requireSameAudit(t *testing.T, label string, got, want svc.DiscordAudit) {
	t.Helper()
	if !got.At.Equal(want.At) {
		t.Fatalf("%s: At=%s, want %s", label, got.At, want.At)
	}
	got.At, want.At = time.Time{}, time.Time{}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("%s: payload=%+v, want %+v", label, got, want)
	}
}

// denialAt returns a mandatory denial with every field a denial may carry.
// Release stays empty because validAuditEvent allows it only on an allowed
// release.activate event.
func denialAt(action string) svc.DiscordAudit {
	return svc.DiscordAudit{
		At:        time.Now().UTC().Truncate(time.Microsecond),
		RequestID: strings.Repeat("e", 32),
		Actor:     strings.Repeat("c", 32),
		Subject:   strings.Repeat("d", 32),
		Action:    action,
		Outcome:   "deny",
		Reason:    "must_preserve",
		Decision:  strings.Repeat("f", 32),
	}
}
