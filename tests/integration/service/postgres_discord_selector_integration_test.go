package service_test

import (
	"context"
	"crypto/sha256"
	"database/sql"
	"encoding/hex"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// selectorFixture is a disposable durable V2 repository on two local PostgreSQL
// 17.12 clusters. It mirrors the setup of the claim-key integration test so that
// UpdateDiscord runs against a real locked row set.
type selectorFixture struct {
	t              *testing.T
	ctx            context.Context
	primaryDB      *sql.DB
	primaryRuntime *sql.DB
	checkpoint     *svc.PostgresCheckpointStore
	journalPath    string
	journal        *svc.FileDenialJournal
	openJournals   []*svc.FileDenialJournal
	store          *svc.PostgresV2Store
	pin            string
}

func newSelectorFixture(t *testing.T) *selectorFixture {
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
	f := &selectorFixture{t: t, ctx: ctx, primaryDB: primaryDB, checkpoint: checkpointStore}
	f.primaryRuntime = openPGDatabase(t, ctx, primary.endpoint(caPath, "postgres", "motchi_primary_runtime"))
	f.journalPath = filepath.Join(t.TempDir(), "denial.journal")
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
	store, err := svc.NewPostgresV2Store(f.primaryRuntime, checkpointStore, journal)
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

// restart reopens the journal and the store, as a process restart would, and
// requires the fenced store to reconcile and become ready again.
func (f *selectorFixture) restart(label string) {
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
	f.store, err = svc.NewPostgresV2Store(f.primaryRuntime, f.checkpoint, journal)
	if err != nil || f.store.RequireInventoryPin(f.pin) != nil || f.store.Initialize(f.ctx) != nil || !f.store.Ready(f.ctx) {
		f.t.Fatalf("%s: restart did not reconcile the staged denial", label)
	}
}

func selectorHex(key string) string {
	sum := sha256.Sum256([]byte("qa-selector-id:" + key))
	return hex.EncodeToString(sum[:])
}

func selectorDigest(key string) [32]byte {
	return sha256.Sum256([]byte("qa-selector-digest:" + key))
}

// makePair creates two disposable claims with distinct IDs, states, browser
// digests and start digests. Every value is derived from tag so that subtests
// never share rows.
func (f *selectorFixture) makePair(tag string) (svc.DiscordClaim, svc.DiscordClaim) {
	f.t.Helper()
	return f.makeClaim(tag, "a"), f.makeClaim(tag, "b")
}

func (f *selectorFixture) makeClaim(tag, which string) svc.DiscordClaim {
	f.t.Helper()
	key := tag + "-" + which
	now := time.Now().UTC().Truncate(time.Microsecond)
	claim := svc.DiscordClaim{
		Challenge: svc.Challenge{ID: selectorHex(key), State: "qa-sel-" + key, ExpiresAt: now.Add(time.Minute)},
		Epoch:     "qa-selector-epoch", Phase: svc.DiscordUnbound, MonoUntil: time.Hour,
		Browser: selectorDigest(key + "-browser"), Start: selectorDigest(key + "-start"),
	}
	if err := f.store.CreateDiscord(f.ctx, claim, now, 0); err != nil {
		f.t.Fatalf("create disposable claim %q: %v", key, err)
	}
	return claim
}

func (f *selectorFixture) denialAt(action string) svc.DiscordAudit {
	return svc.DiscordAudit{At: time.Now().UTC().Truncate(time.Microsecond), Actor: strings.Repeat("c", 32),
		Subject: strings.Repeat("d", 32), Action: action, Outcome: "deny", Reason: "must_preserve"}
}

func (f *selectorFixture) claimRow(id string) (string, int) {
	f.t.Helper()
	var state string
	var phase int
	if err := f.primaryDB.QueryRowContext(f.ctx, `SELECT state,phase FROM public.v2_discord_claims WHERE claim_id=$1`, id).Scan(&state, &phase); err != nil {
		f.t.Fatalf("read claim row %q: %v", id, err)
	}
	return state, phase
}

func (f *selectorFixture) rowCount() int {
	f.t.Helper()
	var n int
	if err := f.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_discord_claims`).Scan(&n); err != nil {
		f.t.Fatalf("count claim rows: %v", err)
	}
	return n
}

func (f *selectorFixture) primaryAuditCount(label, action string) int {
	f.t.Helper()
	var count int
	if err := f.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, action).Scan(&count); err != nil {
		f.t.Fatalf("%s: count primary audit %q: %v", label, action, err)
	}
	return count
}

func (f *selectorFixture) journalPreserved(label, action string) {
	f.t.Helper()
	entries, err := f.journal.EntriesContext(f.ctx)
	if err != nil {
		f.t.Fatalf("%s: read denial journal: %v", label, err)
	}
	for _, entry := range entries {
		if entry.DiscordAudit.Action == action && entry.DiscordAudit.Outcome == "deny" && entry.ID != 0 {
			return
		}
	}
	f.t.Fatalf("%s: staged denial %q was not preserved in the journal: entries=%+v", label, action, entries)
}

type selectorCase struct {
	name string
	// pick returns the selector that addresses claim c through this column.
	pick func(c svc.DiscordClaim) svc.DiscordSelector
	// miss returns a selector that matches no row.
	miss svc.DiscordSelector
}

var discordSelectorCases = []selectorCase{
	{
		name: "State",
		pick: func(c svc.DiscordClaim) svc.DiscordSelector { return svc.DiscordSelector{State: c.State} },
		miss: svc.DiscordSelector{State: "qa-sel-missing"},
	},
	{
		name: "Browser",
		pick: func(c svc.DiscordClaim) svc.DiscordSelector { return svc.DiscordSelector{Browser: c.Browser} },
		miss: svc.DiscordSelector{Browser: selectorDigest("missing-browser")},
	},
	{
		name: "Start",
		pick: func(c svc.DiscordClaim) svc.DiscordSelector { return svc.DiscordSelector{Start: c.Start} },
		miss: svc.DiscordSelector{Start: selectorDigest("missing-start")},
	},
}

// TestDurableV2DiscordSelectorsAddressTheirOwnRow covers each non-ID selector of
// PostgresV2Store.UpdateDiscord: the selector reaches exactly the row it names,
// the write lands on that locked row, a visitor that rebinds the claim ID is
// refused with the denial preserved and admission fenced, and a non-matching
// selector hands the visitor a nil claim without touching any row.
func TestDurableV2DiscordSelectorsAddressTheirOwnRow(t *testing.T) {
	f := newSelectorFixture(t)
	for _, sc := range discordSelectorCases {
		t.Run(sc.name+" selector reaches its own row", func(t *testing.T) {
			tag := "reach-" + strings.ToLower(sc.name)
			a, b := f.makePair(tag)
			denial := f.denialAt("qa.selector_" + strings.ToLower(sc.name) + "_reach")
			err := f.store.UpdateDiscord(f.ctx, sc.pick(a), func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
				if claim == nil || claim.ID != a.ID {
					t.Fatalf("%s selector delivered claim %+v, want row %q", sc.name, claim, a.ID)
				}
				claim.Phase = svc.DiscordTerminal
				return tx.Audit(denial)
			})
			if err != nil {
				t.Fatalf("%s selector write failed: %v", sc.name, err)
			}
			if _, phase := f.claimRow(a.ID); phase != int(svc.DiscordTerminal) {
				t.Fatalf("%s selector did not write its own row: phase=%d", sc.name, phase)
			}
			if _, phase := f.claimRow(b.ID); phase != int(svc.DiscordUnbound) {
				t.Fatalf("%s selector wrote the other row: phase=%d", sc.name, phase)
			}
			if n := f.primaryAuditCount(sc.name+" reach", denial.Action); n != 1 {
				t.Fatalf("%s selector committed %d denials, want 1", sc.name, n)
			}
		})
	}
	for _, sc := range discordSelectorCases {
		t.Run(sc.name+" selector refuses a claim ID rebind", func(t *testing.T) {
			tag := "rebind-" + strings.ToLower(sc.name)
			a, b := f.makePair(tag)
			denial := f.denialAt("qa.selector_" + strings.ToLower(sc.name) + "_rebind")
			err := f.store.UpdateDiscord(f.ctx, sc.pick(a), func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
				// Only the ID changes, so the unique state column cannot stop the write first.
				claim.ID = b.ID
				claim.Phase = svc.DiscordTerminal
				return tx.Audit(denial)
			})
			if !errors.Is(err, svc.ErrV2NotCommitted) {
				t.Fatalf("%s selector rebind was not refused with proven rollback: %v", sc.name, err)
			}
			f.journalPreserved(sc.name+" rebind", denial.Action)
			if f.store.Ready(f.ctx) {
				t.Fatalf("%s selector rebind left durable admission open", sc.name)
			}
			if state, phase := f.claimRow(a.ID); state != a.State || phase != int(svc.DiscordUnbound) {
				t.Fatalf("%s selector rebind altered its locked row: state=%q phase=%d", sc.name, state, phase)
			}
			if state, phase := f.claimRow(b.ID); state != b.State || phase != int(svc.DiscordUnbound) {
				t.Fatalf("%s selector rebind wrote the other row: state=%q phase=%d", sc.name, state, phase)
			}
			if n := f.primaryAuditCount(sc.name+" rebind", denial.Action); n != 0 {
				t.Fatalf("refused %s selector rebind committed its denial to primary audit: count=%d", sc.name, n)
			}
			f.restart(sc.name + " rebind")
		})
	}
	for _, sc := range discordSelectorCases {
		t.Run(sc.name+" selector with no match touches no row", func(t *testing.T) {
			tag := "miss-" + strings.ToLower(sc.name)
			a, b := f.makePair(tag)
			rowsBefore := f.rowCount()
			visited := false
			err := f.store.UpdateDiscord(f.ctx, sc.miss, func(claim *svc.DiscordClaim, _ svc.DiscordTransaction) error {
				visited = true
				if claim != nil {
					t.Fatalf("%s selector with no match delivered claim %+v, want nil", sc.name, claim)
				}
				return nil
			})
			if !visited {
				t.Fatalf("%s selector with no match never reached the visitor: err=%v", sc.name, err)
			}
			if err != nil {
				t.Fatalf("%s selector with no match failed: %v", sc.name, err)
			}
			if n := f.rowCount(); n != rowsBefore {
				t.Fatalf("%s selector with no match changed the row count: before=%d after=%d", sc.name, rowsBefore, n)
			}
			if _, phase := f.claimRow(a.ID); phase != int(svc.DiscordUnbound) {
				t.Fatalf("%s selector with no match changed row a: phase=%d", sc.name, phase)
			}
			if _, phase := f.claimRow(b.ID); phase != int(svc.DiscordUnbound) {
				t.Fatalf("%s selector with no match changed row b: phase=%d", sc.name, phase)
			}
		})
	}
}
