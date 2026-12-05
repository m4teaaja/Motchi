package service_test

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestDurableV2DiscordClaimRowKeyAndEncodingRefusals covers SVC-07b follow-ups
// on PostgresV2Store.UpdateDiscord. A claim that cannot be encoded, a visitor
// that changes the claim ID, and a payload whose ID differs from its row key
// must each roll back, preserve staged denials and leave every row unchanged.
func TestDurableV2DiscordClaimRowKeyAndEncodingRefusals(t *testing.T) {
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
	makeClaim := func(id, state string) svc.DiscordClaim {
		t.Helper()
		now := time.Now().UTC().Truncate(time.Microsecond)
		claim := svc.DiscordClaim{Challenge: svc.Challenge{ID: id, State: state, ExpiresAt: now.Add(time.Minute)},
			Epoch: "qa-claim-row-key", Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
		if err := store.CreateDiscord(ctx, claim, now, 0); err != nil {
			t.Fatalf("create disposable claim %q: %v", state, err)
		}
		return claim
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
	claimRow := func(id string) (string, int) {
		t.Helper()
		var state string
		var phase int
		if err := primaryDB.QueryRowContext(ctx, `SELECT state,phase FROM public.v2_discord_claims WHERE claim_id=$1`, id).Scan(&state, &phase); err != nil {
			t.Fatalf("read claim row %q: %v", id, err)
		}
		return state, phase
	}

	// Positive control: an ordinary guarded write still commits its denial.
	controlClaim := makeClaim(strings.Repeat("0", 32), "qa-claim-key-control")
	controlDenial := denialAt("qa.claim_key_control")
	if err := store.UpdateDiscord(ctx, svc.DiscordSelector{ID: controlClaim.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Phase = svc.DiscordTerminal
		return tx.Audit(controlDenial)
	}); err != nil {
		t.Fatalf("positive control UpdateDiscord failed: %v", err)
	}
	if _, phase := claimRow(controlClaim.ID); phase != int(svc.DiscordTerminal) {
		t.Fatalf("positive control did not commit the terminal claim: phase=%d", phase)
	}
	if n := primaryAuditCount("positive control", controlDenial.Action); n != 1 {
		t.Fatalf("positive control committed %d denials, want 1", n)
	}

	// (a) Claim encoding failure inside the visitor must behave like a claim write failure.
	encodingClaim := makeClaim(strings.Repeat("e", 32), "qa-claim-key-encoding")
	encodingDenial := denialAt("qa.claim_encoding_failure")
	if err := store.UpdateDiscord(ctx, svc.DiscordSelector{ID: encodingClaim.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Phase = svc.DiscordTerminal
		claim.Operation = strings.Repeat("x", 8192)
		return tx.Audit(encodingDenial)
	}); !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("claim encoding failure did not report proven rollback: %v", err)
	}
	journalPreserved("claim encoding failure", encodingDenial.Action)
	if store.Ready(ctx) {
		t.Fatal("claim encoding failure left durable admission open")
	}
	if _, phase := claimRow(encodingClaim.ID); phase != int(svc.DiscordUnbound) {
		t.Fatalf("rolled-back claim encoding failure changed the claim row: phase=%d", phase)
	}
	if n := primaryAuditCount("claim encoding failure", encodingDenial.Action); n != 0 {
		t.Fatalf("rolled-back claim encoding failure committed its denial to primary audit: count=%d", n)
	}
	restart("claim encoding failure")

	// (b1) A visitor that changes claim.ID must not write the other row.
	rowA := makeClaim(strings.Repeat("f", 32), "qa-claim-key-row-a")
	rowB := makeClaim(strings.Repeat("g", 32), "qa-claim-key-row-b")
	rebindDenial := denialAt("qa.claim_id_rebind")
	err = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: rowA.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		// Only the ID changes: a changed state would be stopped by the unique state
		// column and would not exercise the ID check.
		claim.ID = rowB.ID
		claim.Phase = svc.DiscordTerminal
		return tx.Audit(rebindDenial)
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("visitor-changed claim ID was not refused with proven rollback: %v", err)
	}
	journalPreserved("visitor-changed claim ID", rebindDenial.Action)
	if store.Ready(ctx) {
		t.Fatal("visitor-changed claim ID left durable admission open")
	}
	if state, phase := claimRow(rowA.ID); state != rowA.State || phase != int(svc.DiscordUnbound) {
		t.Fatalf("visitor-changed claim ID altered its locked row: state=%q phase=%d", state, phase)
	}
	if state, phase := claimRow(rowB.ID); state != rowB.State || phase != int(svc.DiscordUnbound) {
		t.Fatalf("visitor-changed claim ID wrote the other row: state=%q phase=%d", state, phase)
	}
	if n := primaryAuditCount("visitor-changed claim ID", rebindDenial.Action); n != 0 {
		t.Fatalf("refused claim ID change committed its denial to primary audit: count=%d", n)
	}
	restart("visitor-changed claim ID")

	// (b2) A payload whose ID differs from its row key must fail closed before the visitor runs.
	tamperClaim := makeClaim(strings.Repeat("h", 32), "qa-claim-key-tamper")
	var raw []byte
	if err := primaryDB.QueryRowContext(ctx, `SELECT payload FROM public.v2_discord_claims WHERE claim_id=$1`, tamperClaim.ID).Scan(&raw); err != nil {
		t.Fatalf("read disposable payload: %v", err)
	}
	var fields map[string]json.RawMessage
	if err := json.Unmarshal(raw, &fields); err != nil || fields["ID"] == nil {
		t.Fatalf("payload has no top-level ID field: %v", err)
	}
	fields["ID"] = json.RawMessage(`"` + strings.Repeat("i", 32) + `"`)
	tampered, err := json.Marshal(fields)
	if err != nil {
		t.Fatalf("encode tampered payload: %v", err)
	}
	if _, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_discord_claims SET payload=$2 WHERE claim_id=$1`, tamperClaim.ID, tampered); err != nil {
		t.Fatalf("write tampered payload: %v", err)
	}
	visited := false
	tamperDenial := denialAt("qa.claim_key_mismatch")
	err = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: tamperClaim.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		visited = true
		claim.Phase = svc.DiscordTerminal
		return tx.Audit(tamperDenial)
	})
	if !errors.Is(err, svc.ErrUnavailable) || visited {
		t.Fatalf("payload ID that differs from the row key was not refused before the visitor: visited=%t err=%v", visited, err)
	}
	if store.Ready(ctx) {
		t.Fatal("payload/row key mismatch left durable admission open")
	}
	if _, phase := claimRow(tamperClaim.ID); phase != int(svc.DiscordUnbound) {
		t.Fatalf("payload/row key mismatch changed the claim row: phase=%d", phase)
	}
	if n := primaryAuditCount("payload/row key mismatch", tamperDenial.Action); n != 0 {
		t.Fatalf("refused payload mismatch committed audit: count=%d", n)
	}
	restart("payload row key mismatch")

	// (c1) A commit hook that changes claim.ID must be refused like the visitor.
	hookClaim := makeClaim(strings.Repeat("j", 32), "qa-claim-key-hook")
	hookDenial := denialAt("qa.claim_id_hook_rebind")
	err = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: hookClaim.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Phase = svc.DiscordTerminal
		tx.BeforeCommit(func() error {
			claim.ID = strings.Repeat("k", 32)
			return nil
		})
		return tx.Audit(hookDenial)
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("hook-changed claim ID was not refused with proven rollback: %v", err)
	}
	journalPreserved("hook-changed claim ID", hookDenial.Action)
	if _, phase := claimRow(hookClaim.ID); phase != int(svc.DiscordUnbound) {
		t.Fatalf("hook-changed claim ID altered its row: phase=%d", phase)
	}
	restart("hook-changed claim ID")

	// (c2) A panicking commit hook must preserve the staged denial.
	panicClaim := makeClaim(strings.Repeat("l", 32), "qa-claim-key-hook-panic")
	panicDenial := denialAt("qa.claim_hook_panic")
	recovered := func() (value any) {
		defer func() { value = recover() }()
		_ = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: panicClaim.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
			claim.Phase = svc.DiscordTerminal
			tx.BeforeCommit(func() error { panic("qa hook panic") })
			return tx.Audit(panicDenial)
		})
		return nil
	}()
	if recovered != "qa hook panic" {
		t.Fatalf("hook panic did not reach the caller: %v", recovered)
	}
	journalPreserved("hook panic", panicDenial.Action)
	if store.Ready(ctx) {
		t.Fatal("hook panic left durable admission open")
	}
	if _, phase := claimRow(panicClaim.ID); phase != int(svc.DiscordUnbound) {
		t.Fatalf("hook panic changed the claim row: phase=%d", phase)
	}
	restart("hook panic")

	// (c3) A rebind without any audit or time advance must still fence the store.
	silentClaim := makeClaim(strings.Repeat("n", 32), "qa-claim-key-silent")
	err = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: silentClaim.ID}, func(claim *svc.DiscordClaim, _ svc.DiscordTransaction) error {
		claim.ID = strings.Repeat("o", 32)
		return nil
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) || store.Ready(ctx) {
		t.Fatalf("silent claim ID rebind was not refused and fenced: ready=%t err=%v", store.Ready(ctx), err)
	}
	restart("silent claim ID rebind")

	// The column limit counts characters, so a 64-character multibyte ID stays valid.
	wide := time.Now().UTC().Truncate(time.Microsecond)
	multibyte := svc.DiscordClaim{Challenge: svc.Challenge{ID: strings.Repeat("é", 64), State: "qa-claim-key-multibyte", ExpiresAt: wide.Add(time.Minute)},
		Epoch: "qa-claim-row-key", Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
	if err := store.CreateDiscord(ctx, multibyte, wide, 0); err != nil {
		t.Fatalf("64-character multibyte claim ID was refused: %v", err)
	}
	// (d) An ID the key column would truncate must not be created.
	now := time.Now().UTC().Truncate(time.Microsecond)
	overlong := svc.DiscordClaim{Challenge: svc.Challenge{ID: strings.Repeat("m", 64) + " ", State: "qa-claim-key-overlong", ExpiresAt: now.Add(time.Minute)},
		Epoch: "qa-claim-row-key", Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
	if err := store.CreateDiscord(ctx, overlong, now, 0); !errors.Is(err, svc.ErrInvalid) {
		t.Fatalf("overlong claim ID was not refused: %v", err)
	}
	var overlongRows int
	if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_discord_claims WHERE state=$1`, overlong.State).Scan(&overlongRows); err != nil || overlongRows != 0 {
		t.Fatalf("overlong claim ID left %d rows: %v", overlongRows, err)
	}
}
