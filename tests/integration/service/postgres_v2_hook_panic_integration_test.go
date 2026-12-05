package service_test

import (
	"context"
	"database/sql"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestDurableV2HookPanicPreservesDenialAndFencesAdmission covers commit hooks
// registered through PostgresV2Store.UpdateV2. A panicking BeforeCommit hook
// must roll back, keep its staged denial in the denial journal, write no
// primary audit row, close admission, and let the panic value reach the caller.
// A restart must then reconcile the preserved denial into the primary audit.
func TestDurableV2HookPanicPreservesDenialAndFencesAdmission(t *testing.T) {
	binDir := os.Getenv("MOTCHI_PG_TEST_BIN")
	if binDir == "" {
		t.Skip("set MOTCHI_PG_TEST_BIN to the verified PostgreSQL 17.12 QA bin directory")
	}
	version, err := exec.Command(filepath.Join(binDir, "postgres.exe"), "--version").CombinedOutput()
	if err != nil || !strings.Contains(string(version), "17.12") {
		t.Fatal("MOTCHI_PG_TEST_BIN is not the verified PostgreSQL 17.12 engine")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Minute)
	defer cancel()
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
	primaryRuntimeDB := openPGDatabase(t, ctx, primary.endpoint(caPath, "postgres", "motchi_primary_runtime"))
	journalPath := filepath.Join(t.TempDir(), "denial.journal")
	createGenesisJournal(t, journalPath)
	journal, err := svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("open protected denial journal")
	}
	openJournals := []*svc.FileDenialJournal{journal}
	t.Cleanup(func() {
		for _, current := range openJournals {
			_ = current.Close()
		}
	})
	store, err := svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
	if err != nil {
		t.Fatal("create durable V2 repository")
	}
	fixtureNow := time.Now().UTC().Truncate(time.Second)
	dir, pin, _, host, root, _ := makeInventoryFixtureAt(t, fixtureNow)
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
	restart := func(label string) {
		t.Helper()
		if err := journal.Close(); err != nil {
			t.Fatalf("%s: close journal before recovery: %v", label, err)
		}
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatalf("%s: reopen denial journal: %v", label, err)
		}
		openJournals = append(openJournals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatalf("%s: restart did not reconcile the staged denial", label)
		}
	}
	denialAt := func(action string) svc.DiscordAudit {
		return svc.DiscordAudit{At: time.Now().UTC().Truncate(time.Microsecond), Actor: strings.Repeat("c", 32),
			Subject: strings.Repeat("d", 32), Action: action, Outcome: "deny", Reason: "must_preserve"}
	}
	journalPreserved := func(label, action string) {
		t.Helper()
		entries, err := journal.EntriesContext(ctx)
		if err != nil {
			t.Fatalf("%s: read denial journal: %v", label, err)
		}
		for _, entry := range entries {
			if entry.DiscordAudit.Action == action && entry.DiscordAudit.Outcome == "deny" && entry.ID != 0 {
				return
			}
		}
		t.Fatalf("%s: staged denial %q was not preserved in the journal: entries=%+v", label, action, entries)
	}
	primaryAuditCount := func(label, action string) int {
		t.Helper()
		var count int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, action).Scan(&count); err != nil {
			t.Fatalf("%s: count primary audit %q: %v", label, action, err)
		}
		return count
	}

	// Positive control: an ordinary UpdateV2 with a passing hook commits its denial.
	controlDenial := denialAt("qa.v2_hook_control")
	if err := store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		tx.BeforeCommit(func() error { return nil })
		return tx.Audit(controlDenial)
	}); err != nil {
		t.Fatalf("positive control UpdateV2 failed: %v", err)
	}
	if n := primaryAuditCount("positive control", controlDenial.Action); n != 1 {
		t.Fatalf("positive control committed %d denials, want 1", n)
	}
	if !store.Ready(ctx) {
		t.Fatal("positive control closed durable admission")
	}

	// A commit hook that panics must not lose the staged mandatory denial.
	panicDenial := denialAt("qa.v2_hook_panic")
	recovered := func() (value any) {
		defer func() { value = recover() }()
		_ = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
			tx.BeforeCommit(func() error { panic("qa v2 hook panic") })
			return tx.Audit(panicDenial)
		})
		return nil
	}()
	if recovered != "qa v2 hook panic" {
		t.Fatalf("UpdateV2 hook panic did not reach the caller: %v", recovered)
	}
	journalPreserved("UpdateV2 hook panic", panicDenial.Action)
	if store.Ready(ctx) {
		t.Fatal("UpdateV2 hook panic left durable admission open")
	}
	if n := primaryAuditCount("UpdateV2 hook panic", panicDenial.Action); n != 0 {
		t.Fatalf("rolled-back UpdateV2 hook panic committed its denial to primary audit: count=%d", n)
	}
	restart("UpdateV2 hook panic")
	if n := primaryAuditCount("UpdateV2 hook panic after restart", panicDenial.Action); n != 1 {
		t.Fatalf("restart did not reconcile the preserved denial into primary audit: count=%d", n)
	}
}
