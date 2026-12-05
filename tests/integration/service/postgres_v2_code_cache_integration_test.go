package service_test

import (
	"context"
	"database/sql"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// codeCacheFixture is a disposable durable V2 store on fresh PostgreSQL 17.12
// clusters. Its setup mirrors TestDurableV2DiscordClaimRowKeyAndEncodingRefusals.
type codeCacheFixture struct {
	t         *testing.T
	ctx       context.Context
	primaryDB *sql.DB
	store     *svc.PostgresV2Store
}

func newCodeCacheFixture(t *testing.T) *codeCacheFixture {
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
	primaryRuntimeDB := openPGDatabase(t, ctx, primary.endpoint(caPath, "postgres", "motchi_primary_runtime"))
	journalPath := filepath.Join(t.TempDir(), "denial.journal")
	createGenesisJournal(t, journalPath)
	journal, err := svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("open protected denial journal")
	}
	t.Cleanup(func() { _ = journal.Close() })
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
	return &codeCacheFixture{t: t, ctx: ctx, primaryDB: primaryDB, store: store}
}

func (f *codeCacheFixture) claim(id, state, epoch string, created time.Time) svc.DiscordClaim {
	return svc.DiscordClaim{Challenge: svc.Challenge{ID: id, State: state, ExpiresAt: created.Add(time.Minute)},
		Epoch: epoch, Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
}

// cacheCode stores a code for the claim through the public guarded write path.
// The visitor changes only the code, so a disposable denial keeps the write committed.
func (f *codeCacheFixture) cacheCode(id, code string) {
	f.t.Helper()
	denial := svc.DiscordAudit{At: time.Now().UTC().Truncate(time.Microsecond), Actor: strings.Repeat("c", 32),
		Subject: strings.Repeat("d", 32), Action: "qa.code_cache_seed", Outcome: "deny", Reason: "must_preserve"}
	err := f.store.UpdateDiscord(f.ctx, svc.DiscordSelector{ID: id}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Code = code
		return tx.Audit(denial)
	})
	if err != nil {
		f.t.Fatalf("cache code for claim %q: %v", id, err)
	}
}

// visibleCode returns the code a visitor sees for the claim ID through UpdateDiscord.
func (f *codeCacheFixture) visibleCode(id string) (code string, found bool) {
	f.t.Helper()
	err := f.store.UpdateDiscord(f.ctx, svc.DiscordSelector{ID: id}, func(claim *svc.DiscordClaim, _ svc.DiscordTransaction) error {
		if claim != nil {
			found = true
			code = claim.Code
		}
		return nil
	})
	if err != nil {
		f.t.Fatalf("read claim %q through UpdateDiscord: %v", id, err)
	}
	return code, found
}

func (f *codeCacheFixture) exec(statement string) {
	f.t.Helper()
	if _, err := f.primaryDB.ExecContext(f.ctx, statement); err != nil {
		f.t.Fatalf("exec %q: %v", statement, err)
	}
}

// TestPostgresV2CreateDiscordSweepEvictsCachedCode: a row that the expired-claim
// sweep inside CreateDiscord deletes must take its cached code with it, so a new
// claim reusing the ID cannot inherit the swept code.
func TestPostgresV2CreateDiscordSweepEvictsCachedCode(t *testing.T) {
	f := newCodeCacheFixture(t)
	t0 := time.Now().UTC().Truncate(time.Microsecond)
	expired := f.claim(strings.Repeat("s", 32), "qa-code-cache-expired", "qa-code-cache-sweep", t0)
	if err := f.store.CreateDiscord(f.ctx, expired, t0, 0); err != nil {
		t.Fatalf("create expiring claim: %v", err)
	}
	f.cacheCode(expired.ID, "qa-code-cache-stale")
	if code, found := f.visibleCode(expired.ID); !found || code != "qa-code-cache-stale" {
		t.Fatalf("control: cached code not visible before expiry: found=%t code=%q", found, code)
	}
	// Two minutes later the sweep inside CreateDiscord deletes the expired row.
	t1 := t0.Add(2 * time.Minute)
	sweeper := f.claim(strings.Repeat("w", 32), "qa-code-cache-sweeper", "qa-code-cache-sweep", t1)
	if err := f.store.CreateDiscord(f.ctx, sweeper, t1, 0); err != nil {
		t.Fatalf("sweeping CreateDiscord failed: %v", err)
	}
	// The swept ID is reused without a code.
	reborn := f.claim(expired.ID, "qa-code-cache-reborn", "qa-code-cache-sweep", t1)
	if err := f.store.CreateDiscord(f.ctx, reborn, t1, 0); err != nil {
		t.Fatalf("reusing the swept claim ID failed: %v", err)
	}
	code, found := f.visibleCode(expired.ID)
	if !found {
		t.Fatal("reused claim ID is not visible through UpdateDiscord")
	}
	if code != "" {
		t.Fatalf("visitor saw code %q cached for a row the sweep deleted", code)
	}
}

// TestPostgresV2InvalidateDiscordCodeCacheFollowsCommittedDelete: a cached code is
// evicted only once the epoch DELETE has committed. A rolled-back DELETE must keep
// its row and the cached code together.
func TestPostgresV2InvalidateDiscordCodeCacheFollowsCommittedDelete(t *testing.T) {
	f := newCodeCacheFixture(t)
	const epoch = "qa-code-cache-epoch"
	now := time.Now().UTC().Truncate(time.Microsecond)
	row := f.claim(strings.Repeat("v", 32), "qa-code-cache-row", epoch, now)
	if err := f.store.CreateDiscord(f.ctx, row, now, 0); err != nil {
		t.Fatalf("create claim: %v", err)
	}
	f.cacheCode(row.ID, "qa-code-cache-kept")

	// Fault injection in the disposable primary cluster: the audit insert that
	// follows the epoch DELETE raises, so the DELETE rolls back. InvalidateDiscord
	// returns ErrUnavailable without fencing the store, and the row survives.
	f.exec(`CREATE FUNCTION public.qa_code_cache_refuse_audit() RETURNS trigger LANGUAGE plpgsql AS $$BEGIN RAISE EXCEPTION 'qa audit insert refused'; END$$`)
	f.exec(`CREATE TRIGGER qa_code_cache_refuse_audit BEFORE INSERT ON public.v2_audit_events FOR EACH ROW EXECUTE FUNCTION public.qa_code_cache_refuse_audit()`)
	err := f.store.InvalidateDiscord(f.ctx, epoch)
	f.exec(`DROP TRIGGER qa_code_cache_refuse_audit ON public.v2_audit_events`)
	f.exec(`DROP FUNCTION public.qa_code_cache_refuse_audit()`)
	if !errors.Is(err, svc.ErrUnavailable) {
		t.Fatalf("refused audit did not fail the invalidation with ErrUnavailable: %v", err)
	}
	if code, found := f.visibleCode(row.ID); !found || code != "qa-code-cache-kept" {
		t.Fatalf("rolled-back invalidation evicted the cached code of a surviving row: found=%t code=%q", found, code)
	}

	// A committed invalidation deletes the row, and its code must go with it.
	if err := f.store.InvalidateDiscord(f.ctx, epoch); err != nil {
		t.Fatalf("committed invalidation failed: %v", err)
	}
	if _, found := f.visibleCode(row.ID); found {
		t.Fatal("committed invalidation left the claim row")
	}
	reborn := f.claim(row.ID, "qa-code-cache-reborn", "qa-code-cache-after", time.Now().UTC().Truncate(time.Microsecond))
	if err := f.store.CreateDiscord(f.ctx, reborn, time.Now().UTC().Truncate(time.Microsecond), 0); err != nil {
		t.Fatalf("reusing the invalidated claim ID failed: %v", err)
	}
	if code, found := f.visibleCode(row.ID); !found || code != "" {
		t.Fatalf("reused claim ID inherited a code after a committed invalidation: found=%t code=%q", found, code)
	}
}

// TestPostgresV2ReopenDropsCachedCodes: a commit with an unknown outcome may
// have deleted or ended rows whose codes are still cached, so reopening the same
// store starts with no cached codes, like a restart.
func TestPostgresV2ReopenDropsCachedCodes(t *testing.T) {
	f := newCodeCacheFixture(t)
	now := time.Now().UTC().Truncate(time.Microsecond)
	row := f.claim(strings.Repeat("r", 32), "qa-code-cache-reopen", "qa-code-cache-reopen", now)
	if err := f.store.CreateDiscord(f.ctx, row, now, 0); err != nil {
		t.Fatalf("create claim: %v", err)
	}
	f.cacheCode(row.ID, "qa-code-cache-before-reopen")
	if err := f.store.Initialize(f.ctx); err != nil {
		t.Fatalf("reopen the same store: %v", err)
	}
	if code, found := f.visibleCode(row.ID); !found || code != "" {
		t.Fatalf("reopened store kept a cached code: found=%t code=%q", found, code)
	}
}
