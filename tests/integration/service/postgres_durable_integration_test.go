package service_test

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"database/sql"
	"encoding/base64"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore(t *testing.T) {
	binDir := os.Getenv("MOTCHI_PG_TEST_BIN")
	if binDir == "" {
		t.Skip("set MOTCHI_PG_TEST_BIN to the verified PostgreSQL 17.12 QA bin directory")
	}
	if os.Getenv("MOTCHI_PANICNIL_TEST_CHILD") != "1" {
		cmd := exec.Command(os.Args[0], "-test.v", "-test.run=^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$")
		cmd.Env = make([]string, 0, len(os.Environ())+2)
		for _, entry := range os.Environ() {
			if !strings.HasPrefix(entry, "GODEBUG=") && !strings.HasPrefix(entry, "MOTCHI_PANICNIL_TEST_CHILD=") {
				cmd.Env = append(cmd.Env, entry)
			}
		}
		cmd.Env = append(cmd.Env, "GODEBUG=panicnil=1", "MOTCHI_PANICNIL_TEST_CHILD=1")
		output, err := cmd.CombinedOutput()
		if err != nil {
			t.Fatalf("durable PostgreSQL regression child failed with GODEBUG=panicnil=1: %v\n%s", err, output)
		}
		t.Logf("durable PostgreSQL regression child passed with GODEBUG=panicnil=1:\n%s", output)
		return
	}
	version, err := exec.Command(filepath.Join(binDir, "postgres.exe"), "--version").CombinedOutput()
	if err != nil || !strings.Contains(string(version), "17.12") {
		t.Fatal("MOTCHI_PG_TEST_BIN is not the verified PostgreSQL 17.12 engine")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 2*time.Minute)
	defer cancel()
	ca, cert, key := makePGCertificate(t)
	primary := startPGCluster(t, ctx, binDir, filepath.Join(t.TempDir(), "primary"), ca, cert, key)
	checkpoint := startPGCluster(t, ctx, binDir, filepath.Join(t.TempDir(), "checkpoint"), ca, cert, key)
	t.Logf("disposable PostgreSQL data roots: primary=%s checkpoint=%s", primary.data, checkpoint.data)
	primaryDB := openPGDatabase(t, ctx, primary.endpoint(ca, "postgres", "postgres"))
	checkpointAdmin := openPGDatabase(t, ctx, checkpoint.endpoint(ca, "postgres", "postgres"))
	if _, err := checkpointAdmin.ExecContext(ctx, `CREATE ROLE motchi_checkpoint_owner NOLOGIN`); err != nil {
		t.Fatal("create checkpoint owner role")
	}
	if _, err := checkpointAdmin.ExecContext(ctx, `CREATE ROLE motchi_checkpoint_runtime LOGIN PASSWORD '`+checkpoint.runtimePassword+`'`); err != nil {
		t.Fatal("create checkpoint runtime role")
	}
	if _, err := checkpointAdmin.ExecContext(ctx, `GRANT motchi_checkpoint_owner TO postgres`); err != nil {
		t.Fatal("grant temporary migration membership")
	}
	if _, err := checkpointAdmin.ExecContext(ctx, `GRANT CREATE ON DATABASE postgres TO motchi_checkpoint_owner`); err != nil {
		t.Fatal("grant checkpoint schema creation")
	}
	if err := (&svc.PostgresStore{DB: primaryDB}).Migrate(ctx); err != nil {
		t.Fatalf("primary migration failed: %v", err)
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE ROLE motchi_primary_runtime LOGIN PASSWORD '`+primary.runtimePassword+`'`); err != nil {
		t.Fatal("create primary runtime role")
	}
	primaryRuntimeGrants := []string{
		`GRANT USAGE ON SCHEMA public TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE ON public.accounts,public.devices,public.support_decisions TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE,DELETE ON public.v2_accounts,public.v2_tokens,public.v2_token_tombstones,public.v2_discord_claims TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT ON public.v2_audit_events TO motchi_primary_runtime`,
		`GRANT SELECT,UPDATE ON public.v2_audit_checkpoint,public.v2_service_state TO motchi_primary_runtime`,
	}
	for _, grant := range primaryRuntimeGrants {
		if _, err := primaryDB.ExecContext(ctx, grant); err != nil {
			t.Fatalf("grant primary runtime privileges: %v", err)
		}
	}
	checkpointAdminStore, err := svc.NewPostgresCheckpointStore(checkpointAdmin)
	if err != nil || checkpointAdminStore.Migrate(ctx) != nil {
		t.Fatal("checkpoint migration failed")
	}
	checkpointRuntimeDB := openPGDatabase(t, ctx, checkpoint.endpoint(ca, "postgres", "motchi_checkpoint_runtime"))
	checkpointStore, err := svc.NewPostgresCheckpointStore(checkpointRuntimeDB)
	if err != nil {
		t.Fatal("create runtime checkpoint store")
	}
	if _, err := checkpointRuntimeDB.ExecContext(ctx, `UPDATE motchi_checkpoint.state SET audit_last_event_id=1`); err == nil {
		t.Fatal("checkpoint runtime role received direct table DML")
	}
	primaryRuntimeDB := openPGDatabase(t, ctx, primary.endpoint(ca, "postgres", "motchi_primary_runtime"))
	var schemaCreate, migrationWrite bool
	if err := primaryRuntimeDB.QueryRowContext(ctx, `SELECT has_schema_privilege(current_user,'public','CREATE'),has_table_privilege(current_user,'public.motchi_schema_migrations','INSERT')`).Scan(&schemaCreate, &migrationWrite); err != nil || schemaCreate || migrationWrite {
		t.Fatal("primary runtime role received schema DDL or migration metadata privileges")
	}
	protected, err := checkpointStore.LoadProtected(ctx)
	if err != nil || protected.InventoryPin != "" {
		t.Fatal("checkpoint runtime could not read its genesis state")
	}
	journalPath := filepath.Join(t.TempDir(), "denial.journal")
	createGenesisJournal(t, journalPath)
	journal, err := svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("open protected denial journal")
	}
	journals := []*svc.FileDenialJournal{journal}
	t.Cleanup(func() {
		for _, current := range journals {
			_ = current.Close()
		}
	})
	// The application store uses the restricted runtime login. `primaryDB` stays
	// an administrator connection for migrations and restore simulation only.
	store, err := svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
	if err != nil {
		t.Fatal("create durable V2 repository")
	}
	if store.V2Repository() != nil {
		t.Fatal("an unreconciled durable repository escaped its package seal")
	}
	fixtureNow := time.Now().UTC().Truncate(time.Second)
	dir, pin, target, host, root, _ := makeInventoryFixtureAt(t, fixtureNow)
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
	provider, err := svc.NewDiscordV2(durableFlowConfig(), store.V2Repository(), nil, nil, func() (time.Time, time.Duration) {
		now := time.Now()
		return now.UTC(), 0
	})
	if err != nil || provider == nil || !provider.RepositoryAuthorized(false) {
		t.Fatal("reconciled durable V2 repository did not compose into the public provider")
	}
	if serviceExe := strings.TrimSpace(os.Getenv("MOTCHI_SVC_TEST_EXE")); serviceExe != "" {
		if err := store.Close(ctx); err != nil {
			t.Fatal("close harness store before CLI composition")
		}
		runDurableServiceProcess(t, serviceExe, durableServiceConfigValues(t, ca, cert, key, primary, checkpoint, journalPath, dir, pin))
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatal("reopen denial journal after CLI shutdown")
		}
		journals = append(journals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatal("durable store did not recover after CLI shutdown")
		}
		inventory, err = svc.NewSignedInventory(host, root, func() time.Time { return fixtureNow }, store)
		if err != nil || inventory.Activate(ctx, inputs) != nil {
			t.Fatal("signed QA inventory did not rebind after CLI shutdown")
		}
	} else {
		t.Log("svc serve command startup/health/shutdown: NOT_RUN; set MOTCHI_SVC_TEST_EXE")
	}

	t.Run("expiry cleanup commits once and preserves the flow", func(t *testing.T) {
		h, flow, claim := newDurableExpiringFlow(t, store.V2Repository())
		start := h.bind(claim, "56789ABCDEFG", http.StatusSeeOther)
		cookies := start.Result().Cookies()
		if len(cookies) != 1 {
			t.Fatal("durable browser start did not set its binding cookie")
		}
		callbackCode := "qa-oauth-code-expiry-cleanup"
		callback := h.request(http.MethodGet, callbackTarget(claim.State, callbackCode, ""), "", cookies[0].Name+"="+cookies[0].Value)
		checkV2Wire(t, callback, http.StatusSeeOther, "", 0)
		var acceptedBefore time.Time
		if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedBefore); err != nil {
			t.Fatal("read accepted-time floor before cleanup")
		}
		waitDurableTerminal(t, primaryDB, ctx, claim.ID)
		var phase int
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&phase); err != nil || phase != int(svc.DiscordTerminal) {
			t.Fatalf("expiry cleanup did not commit a terminal claim: phase=%d err=%v", phase, err)
		}
		subjectHash := sha256.Sum256([]byte(claim.ID))
		subject := fmt.Sprintf("%x", subjectHash[:16])
		var events int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='deny' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='expired' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, subject).Scan(&events); err != nil || events != 1 {
			t.Fatalf("cleanup audit count=%d, want exactly one: %v", events, err)
		}
		var acceptedAfter time.Time
		if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedAfter); err != nil || !acceptedAfter.Equal(acceptedBefore) {
			t.Fatalf("cleanup advanced accepted time: before=%s after=%s err=%v", acceptedBefore, acceptedAfter, err)
		}
		unrelated := h.create("23456789ABCD", "DEFGHJKMNPQR")
		if unrelated.ID == claim.ID {
			t.Fatal("unrelated challenge reused the expired claim ID")
		}
		if err := flow.Close(ctx); err != nil {
			t.Fatal("close durable cleanup flow")
		}
	})

	t.Run("expired queryless callback attempts request termination cleanup", func(t *testing.T) {
		h, flow, claim, advance := newDurableMutableClockFlow(t, store.V2Repository())
		start := h.bind(claim, "56789ABCDEFG", http.StatusSeeOther)
		cookies := start.Result().Cookies()
		if len(cookies) != 1 {
			t.Fatal("durable browser start did not set its binding cookie")
		}
		advance(121 * time.Second)
		w := h.request(http.MethodGet, qaCallback, "", cookies[0].Name+"="+cookies[0].Value)
		checkV2Wire(t, w, http.StatusServiceUnavailable, "not_ready", 602)
		var phase int
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&phase); err != nil || phase != int(svc.DiscordTerminal) {
			t.Fatalf("request termination did not commit terminal claim: phase=%d err=%v", phase, err)
		}
		subjectHash := sha256.Sum256([]byte(claim.ID))
		subject := fmt.Sprintf("%x", subjectHash[:16])
		var events int
		var requestID string
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*),min(convert_from(event_body,'UTF8')::jsonb->>'RequestID') FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='deny' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='request_termination' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, subject).Scan(&events, &requestID); err != nil || events != 1 || requestID != w.Header().Get("X-Request-ID") {
			t.Fatalf("request termination audit count/id=%d/%q, want one event with GET id %q: %v", events, requestID, w.Header().Get("X-Request-ID"), err)
		}
		if err := flow.Close(ctx); err != nil {
			t.Fatal("close request termination flow")
		}
	})

	t.Run("cleanup sample failure still commits using last qualified time", func(t *testing.T) {
		h, flow, claim, base := newDurableExpiringFlowWithSampleFailure(t, store.V2Repository(), true)
		waitDurableTerminal(t, primaryDB, ctx, claim.ID)
		var phase int
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&phase); err != nil || phase != int(svc.DiscordTerminal) {
			t.Fatalf("failed cleanup sample did not commit terminal claim: phase=%d err=%v", phase, err)
		}
		subjectHash := sha256.Sum256([]byte(claim.ID))
		var eventAt time.Time
		var events int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*),min((convert_from(event_body,'UTF8')::jsonb->>'At')::timestamptz) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, fmt.Sprintf("%x", subjectHash[:16])).Scan(&events, &eventAt); err != nil || events != 1 {
			t.Fatalf("failed-sample cleanup event count=%d, want one: %v", events, err)
		}
		wantAt := base.Add(117 * time.Second)
		if !eventAt.Equal(wantAt) {
			t.Fatalf("failed-sample denial timestamp=%s, want last qualified UTC %s", eventAt, wantAt)
		}
		unrelated := h.request(http.MethodPost, qaChallenge, jsonText(map[string]string{
			"operation": "discord", "devicePublicKey": b64(claim.key.Public().(ed25519.PublicKey)),
			"pkceChallenge": sha64(qaVerifier), "browserStartCommitment": sha64("MOTCHI-DISCORD-START-V2:23456789ABCD"),
			"browserConfirmCommitment": sha64("MOTCHI-DISCORD-CONFIRM-V2:DEFGHJKMNPQR"),
		}), "")
		checkV2Wire(t, unrelated, http.StatusServiceUnavailable, "not_ready", 602)
		originalPoll := h.request(http.MethodPost, qaPoll, jsonText(h.proof(claim, nil, false)), "")
		checkV2Wire(t, originalPoll, http.StatusUnauthorized, "authentication_failed", 301)
		if err := flow.Close(ctx); err != nil {
			t.Fatal("close failed-sample cleanup flow")
		}
	})

	t.Run("missing foreign-epoch and terminal cleanup are no-ops", func(t *testing.T) {
		for _, tc := range []struct {
			name   string
			mutate func(*testing.T, *testClaim)
		}{
			{name: "missing", mutate: func(t *testing.T, claim *testClaim) {
				if _, err := primaryDB.ExecContext(ctx, `DELETE FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID); err != nil {
					t.Fatal("remove claim before its expiry timer")
				}
			}},
			{name: "foreign epoch", mutate: func(t *testing.T, claim *testClaim) {
				_, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_discord_claims SET epoch='foreign',payload=jsonb_set(convert_from(payload,'UTF8')::jsonb,'{Epoch}',to_jsonb('foreign'::text))::text::bytea WHERE claim_id=$1`, claim.ID)
				if err != nil {
					t.Fatal("change claim epoch before its expiry timer")
				}
			}},
			{name: "terminal", mutate: func(t *testing.T, claim *testClaim) {
				_, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_discord_claims SET phase=$2::int,payload=jsonb_set(convert_from(payload,'UTF8')::jsonb,'{Phase}',to_jsonb($2::int))::text::bytea WHERE claim_id=$1`, claim.ID, int(svc.DiscordTerminal))
				if err != nil {
					t.Fatalf("make claim terminal before its expiry timer: %v", err)
				}
			}},
		} {
			t.Run(tc.name, func(t *testing.T) {
				_, flow, claim := newDurableExpiringFlow(t, store.V2Repository())
				tc.mutate(t, claim)
				var beforePhase int
				var beforePayload []byte
				if tc.name != "missing" {
					if err := primaryDB.QueryRowContext(ctx, `SELECT phase,payload FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&beforePhase, &beforePayload); err != nil {
						t.Fatal("read unchanged-row baseline before no-op cleanup")
					}
				}
				lock, err := primaryDB.BeginTx(ctx, nil)
				if err != nil {
					t.Fatal("begin no-op timer synchronization lock")
				}
				if _, err := lock.ExecContext(ctx, `LOCK TABLE public.v2_discord_claims IN ACCESS EXCLUSIVE MODE`); err != nil {
					t.Fatal("lock claim table to observe no-op timer attempt")
				}
				waitDurableCleanupBlocked(t, primaryDB, ctx)
				if err := lock.Commit(); err != nil {
					t.Fatal("release no-op timer synchronization lock")
				}
				waitDurableCleanupFinished(t, primaryDB, ctx)
				subjectHash := sha256.Sum256([]byte(claim.ID))
				var events int
				if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, fmt.Sprintf("%x", subjectHash[:16])).Scan(&events); err != nil || events != 0 {
					t.Fatalf("no-op cleanup audit count=%d, want 0: %v", events, err)
				}
				if tc.name == "missing" {
					var rows int
					if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&rows); err != nil || rows != 0 {
						t.Fatalf("missing claim reappeared after cleanup: rows=%d err=%v", rows, err)
					}
				} else {
					var afterPhase int
					var afterPayload []byte
					if err := primaryDB.QueryRowContext(ctx, `SELECT phase,payload FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&afterPhase, &afterPayload); err != nil || afterPhase != beforePhase || !bytes.Equal(afterPayload, beforePayload) {
						t.Fatalf("no-op cleanup changed claim row: phase %d -> %d, err=%v", beforePhase, afterPhase, err)
					}
				}
				if tc.name != "missing" {
					if _, err := primaryDB.ExecContext(ctx, `DELETE FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID); err != nil {
						t.Fatal("remove no-op test claim after assertions")
					}
				}
				if err := flow.Close(ctx); err != nil {
					t.Fatal("close no-op cleanup flow")
				}
			})
		}
	})

	t.Run("cleanup audit failure fences the flow and preserves the claim", func(t *testing.T) {
		h, _, claim := newDurableExpiringFlow(t, store.V2Repository())
		start := h.bind(claim, "56789ABCDEFG", http.StatusSeeOther)
		cookies := start.Result().Cookies()
		if len(cookies) != 1 {
			t.Fatal("durable browser start did not set its binding cookie before cleanup failure")
		}
		callbackCode := "qa-oauth-code-cleanup-audit-failure"
		callback := h.request(http.MethodGet, callbackTarget(claim.State, callbackCode, ""), "", cookies[0].Name+"="+cookies[0].Value)
		checkV2Wire(t, callback, http.StatusSeeOther, "", 0)
		subjectHash := sha256.Sum256([]byte(claim.ID))
		subject := fmt.Sprintf("%x", subjectHash[:16])
		if _, err := primaryDB.ExecContext(ctx, `CREATE SEQUENCE public.cleanup_audit_attempt_seq`); err != nil {
			t.Fatal("create cleanup audit attempt sentinel")
		}
		if _, err := primaryDB.ExecContext(ctx, `CREATE FUNCTION public.reject_cleanup_audit() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path=pg_catalog,public AS $$ BEGIN IF convert_from(NEW.event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(NEW.event_body,'UTF8')::jsonb->>'Subject'='`+subject+`' THEN PERFORM nextval('public.cleanup_audit_attempt_seq'); RAISE EXCEPTION 'injected cleanup audit failure'; END IF; RETURN NEW; END $$`); err != nil {
			t.Fatal("create cleanup audit failure trigger function")
		}
		if _, err := primaryDB.ExecContext(ctx, `CREATE TRIGGER reject_cleanup_audit BEFORE INSERT ON public.v2_audit_events FOR EACH ROW EXECUTE FUNCTION public.reject_cleanup_audit()`); err != nil {
			t.Fatal("create cleanup audit failure trigger")
		}
		waitCleanupSequence(t, primaryDB, ctx)
		var called bool
		var attempts int64
		if err := primaryDB.QueryRowContext(ctx, `SELECT is_called,last_value FROM public.cleanup_audit_attempt_seq`).Scan(&called, &attempts); err != nil || !called || attempts != 1 {
			t.Fatalf("injected failure did not reach cleanup audit INSERT: is_called=%t last_value=%d err=%v", called, attempts, err)
		}
		var phase int
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&phase); err != nil || phase == int(svc.DiscordTerminal) {
			t.Fatalf("failed cleanup changed the durable claim: phase=%d err=%v", phase, err)
		}
		failedChallenge := h.request(http.MethodPost, qaChallenge, jsonText(map[string]string{
			"operation": "discord", "devicePublicKey": b64(claim.key.Public().(ed25519.PublicKey)),
			"pkceChallenge": sha64(qaVerifier), "browserStartCommitment": sha64("MOTCHI-DISCORD-START-V2:456789ABCDEF"),
			"browserConfirmCommitment": sha64("MOTCHI-DISCORD-CONFIRM-V2:FGHJKMNPQRST"),
		}), "")
		checkV2Wire(t, failedChallenge, http.StatusServiceUnavailable, "not_ready", 602)
		var events int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, subject).Scan(&events); err != nil || events != 0 {
			t.Fatalf("rolled-back cleanup audit count=%d, want 0 before journal recovery: %v", events, err)
		}
		if _, err := primaryDB.ExecContext(ctx, `DROP TRIGGER reject_cleanup_audit ON public.v2_audit_events`); err != nil {
			t.Fatal("drop cleanup audit failure trigger")
		}
		if _, err := primaryDB.ExecContext(ctx, `DROP FUNCTION public.reject_cleanup_audit()`); err != nil {
			t.Fatal("drop cleanup audit failure function")
		}
		if _, err := primaryDB.ExecContext(ctx, `DROP SEQUENCE public.cleanup_audit_attempt_seq`); err != nil {
			t.Fatal("drop cleanup audit failure sequence")
		}
		if err := store.Initialize(ctx); err != nil || !store.Ready(ctx) {
			t.Fatalf("reconcile cleanup denial journal before store close: %v", err)
		}
		if err := store.Close(ctx); err != nil {
			t.Fatal("close durable store before cleanup audit recovery")
		}
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatal("reopen denial journal after cleanup audit failure")
		}
		journals = append(journals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatal("durable store did not recover after cleanup audit failure")
		}
		var recovered int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.cleanup' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='deny' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='expired' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, subject).Scan(&recovered); err != nil || recovered != 1 {
			t.Fatalf("recovered journal denial count=%d, want exact expiry denial: %v", recovered, err)
		}
		inventory, err = svc.NewSignedInventory(host, root, func() time.Time { return fixtureNow }, store)
		if err != nil || inventory.Activate(ctx, inputs) != nil {
			t.Fatal("signed QA inventory did not rebind after cleanup audit recovery")
		}
	})

	t.Run("durable browser start commits its binding and audit", func(t *testing.T) {
		// Reuse the bounded loopback Discord/provider fixtures, but bind this
		// handler to the already-reconciled disposable PostgreSQL repository.
		fixture := newBrowserTest(t, false)
		if err := fixture.flow.Close(ctx); err != nil {
			t.Fatal("close unused in-memory QA flow")
		}

		h := fixture
		flow, err := svc.NewDiscordV2(h.cfg, store.V2Repository(), h.discord, h.transport, func() (time.Time, time.Duration) {
			now := time.Now()
			return now.UTC(), 0
		})
		if err != nil {
			t.Fatal("create durable DiscordV2 browser flow")
		}
		h.flow = flow
		h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x28)}}
		h.handler = h.server.Handler()

		const failedStart, failedConfirm = "456789ABCDEF", "GHJKMNPQRSTV"
		failedClaim := h.create(failedStart, failedConfirm)
		// Revoke only the disposable runtime role's audit insert permission to
		// exercise the real transaction rollback path without a production hook.
		if _, err := primaryDB.ExecContext(ctx, `REVOKE INSERT ON public.v2_audit_events FROM motchi_primary_runtime`); err != nil {
			t.Fatal("disable durable audit insertion for rollback assertion")
		}
		privilegeRestored := false
		restoreAuditInsert := func() error {
			_, err := primaryDB.ExecContext(context.Background(), `GRANT INSERT ON public.v2_audit_events TO motchi_primary_runtime`)
			return err
		}
		t.Cleanup(func() {
			if !privilegeRestored {
				if err := restoreAuditInsert(); err != nil {
					t.Errorf("restore durable audit insertion privilege during cleanup: %v", err)
				}
			}
		})
		failed := h.request(http.MethodPost, qaStart, "code="+failedStart, "")
		checkV2Wire(t, failed, http.StatusServiceUnavailable, "not_ready", 602)
		if failed.Header().Get("Location") != "" || failed.Header().Get("Set-Cookie") != "" {
			t.Fatal("failed durable audit returned redirect or cookie headers")
		}
		var phase int
		var hasBrowser bool
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase,browser_digest IS NOT NULL FROM public.v2_discord_claims WHERE claim_id=$1`, failedClaim.ID).Scan(&phase, &hasBrowser); err != nil || phase != int(svc.DiscordUnbound) || hasBrowser {
			t.Fatal("durable audit failure left the browser claim bound")
		}
		var rows int
		failedClaimHash := sha256.Sum256([]byte(failedClaim.ID))
		failedClaimSubject := fmt.Sprintf("%x", failedClaimHash[:16])
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.start' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='bound' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, failedClaimSubject).Scan(&rows); err != nil || rows != 0 {
			t.Fatal("failed durable start left a successful binding audit row")
		}
		if !store.AdmissionClosed() || store.Ready(ctx) {
			t.Fatal("durable audit failure did not close store admission")
		}
		if err := restoreAuditInsert(); err != nil {
			t.Fatal("restore durable audit insertion privilege")
		}
		privilegeRestored = true
		// A fail-closed store cannot invalidate the flow epoch.
		if err := h.flow.Close(ctx); err == nil {
			t.Fatal("expected close of the fail-closed durable flow to fail")
		}
		if err := store.Close(ctx); err != nil {
			t.Fatal("close fail-closed durable store before recovery")
		}
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatal("reopen denial journal after audit failure")
		}
		journals = append(journals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatal("durable store did not recover after audit failure")
		}
		inventory, err = svc.NewSignedInventory(host, root, func() time.Time { return fixtureNow }, store)
		if err != nil || inventory.Activate(ctx, inputs) != nil {
			t.Fatal("signed QA inventory did not rebind after audit failure")
		}
		flow, err = svc.NewDiscordV2(h.cfg, store.V2Repository(), h.discord, h.transport, func() (time.Time, time.Duration) {
			now := time.Now()
			return now.UTC(), 0
		})
		if err != nil {
			t.Fatal("recreate durable DiscordV2 browser flow after audit failure")
		}
		h.flow = flow
		h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x28)}}
		h.handler = h.server.Handler()

		const successStart, successConfirm = "23456789ABCD", "DEFGHJKMNPQR"
		claim := h.create(successStart, successConfirm)
		var acceptedBefore time.Time
		if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedBefore); err != nil {
			t.Fatal("read accepted-time floor before browser binding")
		}
		start := h.bind(claim, successStart, http.StatusSeeOther)
		var acceptedAfter time.Time
		if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedAfter); err != nil || !acceptedAfter.Equal(acceptedBefore) {
			t.Fatal("browser binding advanced the durable accepted-time floor")
		}
		cookies := start.Result().Cookies()
		if len(cookies) != 1 || cookies[0].Name != "__Host-motchi-discord" {
			t.Fatal("durable browser start did not return its expected binding cookie")
		}
		browserRaw, err := base64.RawURLEncoding.DecodeString(cookies[0].Value)
		if err != nil {
			t.Fatal("durable browser start returned an invalid binding cookie encoding")
		}
		wantBrowserDigest := sha256.Sum256(browserRaw)
		var storedBrowserDigest []byte
		if err := primaryDB.QueryRowContext(ctx, `SELECT browser_digest FROM public.v2_discord_claims WHERE claim_id=$1 AND phase=$2`, claim.ID, svc.DiscordBound).Scan(&storedBrowserDigest); err != nil || !bytes.Equal(storedBrowserDigest, wantBrowserDigest[:]) {
			t.Fatal("durable browser binding was not committed exactly once")
		}
		claimHash := sha256.Sum256([]byte(claim.ID))
		claimSubject := fmt.Sprintf("%x", claimHash[:16])
		const auditMatch = `convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.start' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='bound'`
		const auditSubject = `convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE `+auditMatch+` AND `+auditSubject+` AND convert_from(event_body,'UTF8')::jsonb->>'RequestID'=$2`, claimSubject, start.Header().Get("X-Request-ID")).Scan(&rows); err != nil || rows != 1 {
			t.Fatal("durable start audit tuple was not committed exactly once with the response request ID")
		}
		replay := h.request(http.MethodPost, qaStart, "code="+successStart, "")
		checkV2Wire(t, replay, http.StatusUnauthorized, "authentication_failed", 301)
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE `+auditMatch+` AND `+auditSubject, claimSubject).Scan(&rows); err != nil || rows != 1 {
			t.Fatal("browser replay created a second successful start audit")
		}
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.start' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='deny' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='spent_or_expired' AND `+auditSubject+` AND convert_from(event_body,'UTF8')::jsonb->>'RequestID'=$2`, claimSubject, replay.Header().Get("X-Request-ID")).Scan(&rows); err != nil || rows != 1 {
			t.Fatal("durable browser replay did not commit its existing denial audit")
		}

		callbackCode := "qa-oauth-code-durable-callback"
		callback := h.request(http.MethodGet, callbackTarget(claim.State, callbackCode, ""), "", cookies[0].Name+"="+cookies[0].Value)
		checkV2Wire(t, callback, http.StatusSeeOther, "", 0)
		if callback.Header().Get("Location") != qaCallback {
			t.Fatal("successful durable callback did not strip its query")
		}
		var callbackAccepted time.Time
		if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&callbackAccepted); err != nil || !callbackAccepted.Equal(acceptedBefore) {
			t.Fatal("durable callback staging advanced the accepted-time floor")
		}
		var callbackPhase int
		var callbackPayload []byte
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase,payload FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&callbackPhase, &callbackPayload); err != nil || callbackPhase != int(svc.DiscordStaged) || bytes.Contains(callbackPayload, []byte(callbackCode)) {
			t.Fatal("durable callback did not stage its phase without persisting the OAuth code")
		}
		callbackMatch := `convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.callback' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='staged'`
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE `+callbackMatch+` AND `+auditSubject+` AND convert_from(event_body,'UTF8')::jsonb->>'RequestID'=$2`, claimSubject, callback.Header().Get("X-Request-ID")).Scan(&rows); err != nil || rows != 1 {
			t.Fatal("durable callback allow tuple was not committed exactly once with the production subject and request ID")
		}

		const failedCallbackStart, failedCallbackConfirm = "3456789ABCDE", "FGHJKMNPQRST"
		failedCallbackClaim := h.create(failedCallbackStart, failedCallbackConfirm)
		failedCallbackStartResponse := h.bind(failedCallbackClaim, failedCallbackStart, http.StatusSeeOther)
		failedCallbackSubjectHash := sha256.Sum256([]byte(failedCallbackClaim.ID))
		failedCallbackSubject := fmt.Sprintf("%x", failedCallbackSubjectHash[:16])
		if _, err := primaryDB.ExecContext(ctx, `CREATE SEQUENCE public.callback_audit_attempt_seq`); err != nil {
			t.Fatal("create callback audit attempt sentinel")
		}
		if _, err := primaryDB.ExecContext(ctx, `CREATE FUNCTION public.reject_callback_audit() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path=pg_catalog,public AS $$ BEGIN IF convert_from(NEW.event_body,'UTF8')::jsonb->>'Action'='discord.callback' AND convert_from(NEW.event_body,'UTF8')::jsonb->>'Subject'='`+failedCallbackSubject+`' THEN PERFORM nextval('public.callback_audit_attempt_seq'); RAISE EXCEPTION 'injected callback audit failure'; END IF; RETURN NEW; END $$`); err != nil {
			t.Fatal("create callback audit failure trigger function")
		}
		if _, err := primaryDB.ExecContext(ctx, `CREATE TRIGGER reject_callback_audit BEFORE INSERT ON public.v2_audit_events FOR EACH ROW EXECUTE FUNCTION public.reject_callback_audit()`); err != nil {
			t.Fatal("create callback audit failure trigger")
		}
		dropCallbackAuditFailure := func() error {
			dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
			defer cancel()
			if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS reject_callback_audit ON public.v2_audit_events`); err != nil {
				return err
			}
			if _, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.reject_callback_audit()`); err != nil {
				return err
			}
			_, err := primaryDB.ExecContext(dropCtx, `DROP SEQUENCE IF EXISTS public.callback_audit_attempt_seq`)
			return err
		}
		t.Cleanup(func() {
			if err := dropCallbackAuditFailure(); err != nil {
				t.Errorf("drop callback audit failure trigger: %v", err)
			}
		})
		failedCallbackCode := "qa-oauth-code-rollback-callback"
		failedCallback := h.request(http.MethodGet, callbackTarget(failedCallbackClaim.State, failedCallbackCode, ""), "", failedCallbackStartResponse.Result().Cookies()[0].Name+"="+failedCallbackStartResponse.Result().Cookies()[0].Value)
		checkV2Wire(t, failedCallback, http.StatusServiceUnavailable, "not_ready", 602)
		if failedCallback.Header().Get("Location") != "" || bytes.Contains(failedCallback.Body.Bytes(), []byte(failedCallbackCode)) {
			t.Fatal("failed durable callback exposed a redirect or its OAuth code")
		}
		var callbackSequenceCalled bool
		var callbackAttempts int64
		if err := primaryDB.QueryRowContext(ctx, `SELECT is_called,last_value FROM public.callback_audit_attempt_seq`).Scan(&callbackSequenceCalled, &callbackAttempts); err != nil || !callbackSequenceCalled || callbackAttempts != 1 {
			t.Fatalf("forced failure did not reach the callback audit insert: is_called=%t last_value=%d err=%v", callbackSequenceCalled, callbackAttempts, err)
		}
		var failedPhase int
		var failedPayload []byte
		if err := primaryDB.QueryRowContext(ctx, `SELECT phase,payload FROM public.v2_discord_claims WHERE claim_id=$1`, failedCallbackClaim.ID).Scan(&failedPhase, &failedPayload); err != nil || failedPhase != int(svc.DiscordBound) || bytes.Contains(failedPayload, []byte(failedCallbackCode)) {
			t.Fatal("pre-commit callback audit failure did not leave the claim bound without persisting the code")
		}
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE `+callbackMatch+` AND `+auditSubject, failedCallbackSubject).Scan(&rows); err != nil || rows != 0 {
			t.Fatal("pre-commit callback audit failure left a committed allow event")
		}
		if !store.AdmissionClosed() || store.Ready(ctx) {
			t.Fatal("durable callback audit failure did not close store admission")
		}
		journalEntries, err := journal.EntriesContext(ctx)
		if err != nil || len(journalEntries) != 0 {
			t.Fatalf("allow-only callback audit batch was not excluded from the denial journal: entries=%v err=%v", journalEntries, err)
		}
		if err := dropCallbackAuditFailure(); err != nil {
			t.Fatal("drop callback audit failure trigger")
		}
		if err := h.flow.Close(ctx); err == nil {
			t.Fatal("expected close of the fail-closed durable callback flow to fail")
		}
		if err := store.Close(ctx); err != nil {
			t.Fatal("close fail-closed durable store before callback recovery")
		}
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatal("reopen denial journal after callback audit failure")
		}
		journals = append(journals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatal("durable store did not recover after callback audit failure")
		}
		inventory, err = svc.NewSignedInventory(host, root, func() time.Time { return fixtureNow }, store)
		if err != nil || inventory.Activate(ctx, inputs) != nil {
			t.Fatal("signed QA inventory did not rebind after callback audit failure")
		}
		flow, err = svc.NewDiscordV2(h.cfg, store.V2Repository(), h.discord, h.transport, func() (time.Time, time.Duration) {
			now := time.Now()
			return now.UTC(), 0
		})
		if err != nil {
			t.Fatal("recreate durable DiscordV2 browser flow after callback audit failure")
		}
		h.flow = flow
		h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x28)}}
		h.handler = h.server.Handler()
	})

	t.Run("disabled account protected artifact denial is durably audited", func(t *testing.T) {
		const disabledAccount, adminAccount = "777777777777777777", "888888888888888888"
		h := &authTest{browserTest: newBrowserTest(t, false)}
		if err := h.flow.Close(ctx); err != nil {
			t.Fatal("close unused in-memory QA flow")
		}
		flow, err := svc.NewDiscordV2(h.cfg, store.V2Repository(), h.discord, h.transport, func() (time.Time, time.Duration) {
			now := time.Now()
			return now.UTC(), 0
		})
		if err != nil {
			t.Fatalf("create durable DiscordV2 HTTP flow: %v", err)
		}
		h.flow = flow
		h.server = &svc.Server{DiscordV2: flow, Inventory: inventory,
			SupportVerifier: &svc.StaticSupportVerifier{Allowed: map[string]bool{disabledAccount: true, adminAccount: true}},
			Config:          svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x29)}}
		h.handler = h.server.Handler()

		claim := h.create(qaStartCode, qaConfirmCode)
		var flowEpoch string
		if err := primaryDB.QueryRowContext(ctx, `SELECT epoch FROM public.v2_discord_claims WHERE claim_id=$1`, claim.ID).Scan(&flowEpoch); err != nil || flowEpoch == "" {
			t.Fatal("read the live DiscordV2 service epoch from its persisted HTTP challenge")
		}
		userRaw, adminRaw := bytes32(0x73), bytes32(0x74)
		userToken, adminToken := base64.RawURLEncoding.EncodeToString(userRaw), base64.RawURLEncoding.EncodeToString(adminRaw)
		userDigest, adminDigest := sha256.Sum256(userRaw), sha256.Sum256(adminRaw)
		h.discord.members[disabledAccount], h.discord.members[adminAccount] = true, true
		h.discord.roles[disabledAccount], h.discord.roles[adminAccount] = []string{"3"}, []string{"4"}
		registered := time.Now().UTC().Truncate(time.Second)
		if err := store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
			for _, fixture := range []struct {
				id, deviceID string
				publicKey    byte
				digest       [32]byte
			}{{id: disabledAccount, deviceID: strings.Repeat("7", 32), publicKey: 0x45, digest: userDigest},
				{id: adminAccount, deviceID: strings.Repeat("8", 32), publicKey: 0x46, digest: adminDigest}} {
				account, err := tx.Account(fixture.id, true)
				if err != nil || account == nil {
					return errors.New("QA account could not be created")
				}
				account.AccountEpoch, account.DeviceEpoch = 1, 1
				account.Device = svc.Device{ID: fixture.deviceID, AccountID: fixture.id, PublicKey: bytes32(fixture.publicKey),
					HWIDSignal: strings.Repeat("f", 64), RegisteredAt: registered}
				account.Access[0] = svc.V2Token{Digest: fixture.digest, IssuedAt: registered, ExpiresAt: registered.Add(5 * time.Minute),
					MonoUntil: time.Hour, Epoch: flowEpoch, AccountEpoch: account.AccountEpoch, DeviceEpoch: account.DeviceEpoch}
			}
			return tx.Audit(svc.DiscordAudit{At: registered, Actor: strings.Repeat("a", 32), Subject: strings.Repeat("b", 32),
				Action: "qa.persistence", Outcome: "allow", Reason: "current-flow-epoch-fixtures"})
		}); err != nil {
			t.Fatalf("persist same-epoch enabled QA accounts and bearers: %v", err)
		}

		allowed := h.protected(http.MethodGet, releasePath(inputs[0]), "", userToken)
		checkV2Wire(t, allowed, http.StatusOK, "", 0)
		if !bytes.Equal(allowed.Body.Bytes(), target) {
			t.Fatal("enabled-account protected fetch did not return the accepted artifact bytes")
		}

		adminDisablePath := "/v2/admin/accounts/" + disabledAccount + "/disable"
		checkV2Wire(t, h.protected(http.MethodPost, adminDisablePath, qaReason, adminToken), http.StatusNoContent, "", 0)
		denied := h.protected(http.MethodGet, releasePath(inputs[0]), "", userToken)
		checkV2Wire(t, denied, http.StatusUnauthorized, "unauthenticated", 302)
		requestID := denied.Header().Get("X-Request-ID")
		responseBody := denied.Body.Bytes()
		if got, want := string(responseBody), `{"error":"unauthenticated","requestId":"`+requestID+`"}`; got != want {
			t.Fatalf("disabled-account protected response differs from the frozen 401: status=%d body length=%d", denied.Code, len(responseBody))
		}
		if strings.Contains(string(responseBody), inventoryImage) || strings.Contains(string(responseBody), string(target)) {
			t.Fatal("disabled-account response contained fixture artifact bytes")
		}
		contentLengths := denied.Header().Values("Content-Length")
		if len(contentLengths) > 1 || len(contentLengths) == 1 && contentLengths[0] != fmt.Sprint(len(responseBody)) {
			t.Fatalf("disabled-account response has invalid Content-Length: %d values for %d body bytes", len(contentLengths), len(responseBody))
		}
		for name, values := range denied.Header() {
			if strings.Contains(name, inventoryImage) || strings.Contains(name, string(target)) {
				t.Fatal("disabled-account response header name contained fixture artifact bytes")
			}
			for _, value := range values {
				if strings.Contains(value, inventoryImage) || strings.Contains(value, string(target)) {
					t.Fatal("disabled-account response header value contained fixture artifact bytes")
				}
			}
		}

		rows, err := primaryDB.QueryContext(ctx, `SELECT event_body FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'RequestID'=$1`, requestID)
		if err != nil {
			t.Fatalf("query durable audit row through administrator connection: %v", err)
		}
		defer rows.Close()
		matches := 0
		for rows.Next() {
			var body []byte
			if err := rows.Scan(&body); err != nil {
				t.Fatalf("read durable audit event body: %v", err)
			}
			var event svc.AuditEvent
			if err := json.Unmarshal(body, &event); err != nil {
				t.Fatalf("decode durable audit event body: %v", err)
			}
			if event.RequestID != requestID || event.Action != "bearer.authorization" || event.Outcome != "deny" || event.Reason != "invalidated" {
				t.Fatalf("request %s has unexpected durable denial event: %+v", requestID, event)
			}
			matches++
		}
		if err := rows.Err(); err != nil {
			t.Fatalf("finish durable audit query: %v", err)
		}
		if matches != 1 {
			t.Fatalf("disabled-account response request ID matched %d durable audit events, want exactly one", matches)
		}
	})

	accessDigest := sha256.Sum256([]byte("disposable QA access token"))
	refreshDigest := sha256.Sum256([]byte("disposable QA refresh token"))
	registered := time.Now().UTC().Truncate(time.Second)
	audit := svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("a", 32), Subject: strings.Repeat("b", 32),
		Action: "qa.persistence", Outcome: "allow", Reason: "committed"}
	err = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		account, err := tx.Account("123456789012345678", true)
		if err != nil || account == nil {
			return errors.New("test account could not be created")
		}
		account.Device = svc.Device{ID: strings.Repeat("d", 32), AccountID: account.DiscordID, PublicKey: bytes32(0x44),
			HWIDSignal: strings.Repeat("c", 64), RegisteredAt: registered}
		account.Access[0] = svc.V2Token{Digest: accessDigest, IssuedAt: registered, ExpiresAt: registered.Add(5 * time.Minute),
			MonoUntil: time.Hour, Epoch: "qa-epoch-1", AccountEpoch: account.AccountEpoch, DeviceEpoch: account.DeviceEpoch}
		account.Refresh = svc.V2Refresh{V2Token: svc.V2Token{Digest: refreshDigest, IssuedAt: registered,
			ExpiresAt: registered.Add(30 * 24 * time.Hour), MonoUntil: 30 * 24 * time.Hour, Epoch: "qa-epoch-1",
			AccountEpoch: account.AccountEpoch, DeviceEpoch: account.DeviceEpoch}, LinkedAccess: accessDigest}
		return tx.Audit(audit)
	})
	if err != nil {
		t.Fatalf("durable V2 account/token transaction failed: %v", err)
	}
	if err := store.GuardV2(ctx, accessDigest, func(account *svc.V2Account, _ time.Time) error {
		if account == nil || account.DiscordID != "123456789012345678" || account.Access[0].Digest != accessDigest || account.Refresh.Digest != refreshDigest {
			return errors.New("durable token/account state mismatch")
		}
		return nil
	}); err != nil {
		t.Fatalf("token lookup did not reconcile with the SQL index: %v", err)
	}
	assertV2SharedLockReleased := func(label string) {
		t.Helper()
		var acquired bool
		// primaryDB is a separate pool from the service's runtime connection,
		// so this probes the shared session lock from another PostgreSQL session.
		if err := primaryDB.QueryRowContext(ctx, `SELECT pg_try_advisory_xact_lock($1)`, int64(774118206)).Scan(&acquired); err != nil {
			t.Fatalf("%s: probe exclusive V2 lock: %v", label, err)
		}
		if !acquired {
			t.Fatalf("%s: GuardV2 left its shared session lock held", label)
		}
	}
	assertExclusiveV2UpdateProgresses := func(label string) {
		t.Helper()
		visited := false
		updateErr := store.UpdateV2(ctx, func(svc.V2Transaction) error {
			visited = true
			return nil
		})
		if !visited || updateErr != nil {
			t.Fatalf("%s: exclusive V2 update did not reach and commit its callback: visited=%t err=%v", label, visited, updateErr)
		}
	}
	guardErr := errors.New("injected GuardV2 callback error")
	if err := store.GuardV2(ctx, accessDigest, func(*svc.V2Account, time.Time) error { return guardErr }); !errors.Is(err, guardErr) {
		t.Fatalf("GuardV2 did not preserve callback error: %v", err)
	}
	assertV2SharedLockReleased("callback error")
	assertExclusiveV2UpdateProgresses("callback error")
	func() {
		defer func() {
			recovered, ok := recover().(error)
			if !ok || !errors.Is(recovered, guardErr) {
				t.Fatalf("GuardV2 did not propagate callback panic: %v", recovered)
			}
		}()
		_ = store.GuardV2(ctx, accessDigest, func(*svc.V2Account, time.Time) error { panic(guardErr) })
		t.Fatal("GuardV2 callback panic was swallowed")
	}()
	assertV2SharedLockReleased("callback panic")
	assertExclusiveV2UpdateProgresses("callback panic")
	restartStoreWithJournal := func(label string) {
		t.Helper()
		if err := journal.Close(); err != nil {
			t.Fatalf("%s: close journal before recovery", label)
		}
		journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
		if err != nil {
			t.Fatalf("%s: reopen denial journal", label)
		}
		journals = append(journals, journal)
		store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
		if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
			t.Fatalf("%s: restart did not reconcile the staged denial", label)
		}
	}
	const tokenReplaceAccount = "123456789012345678"
	tokenReplaceSubjectHash := sha256.Sum256([]byte("motchi.v2.internal:" + tokenReplaceAccount))
	tokenReplaceSubject := fmt.Sprintf("%x", tokenReplaceSubjectHash[:16])
	const tokenReplaceAction = "qa.token_replacement"
	queryTokenReplaceAudit := func(reason string) int {
		t.Helper()
		var count int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1 AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'=$2 AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$3`, tokenReplaceAction, reason, tokenReplaceSubject).Scan(&count); err != nil {
			t.Fatalf("query token replacement audit %q: %v", reason, err)
		}
		return count
	}
	positiveTokenAudit := svc.DiscordAudit{At: time.Now().UTC(), Actor: fmt.Sprintf("%x", sha256.Sum256([]byte("motchi.v2.internal:"+tokenReplaceAction)))[:32], Subject: tokenReplaceSubject,
		Action: tokenReplaceAction, Outcome: "allow", Reason: "positive_control"}
	if err := store.UpdateV2(ctx, func(tx svc.V2Transaction) error { return tx.Audit(positiveTokenAudit) }); err != nil {
		t.Fatalf("commit token replacement audit positive control: %v", err)
	}
	if count := queryTokenReplaceAudit("positive_control"); count != 1 {
		t.Fatalf("production subject hash audit query matched %d positive controls, want 1", count)
	}

	var tokenStateBefore []byte
	if err := primaryDB.QueryRowContext(ctx, `SELECT state FROM public.v2_accounts WHERE account_id=$1`, tokenReplaceAccount).Scan(&tokenStateBefore); err != nil {
		t.Fatalf("snapshot token account state: %v", err)
	}
	var disabledBefore bool
	var accountEpochBefore, deviceEpochBefore int64
	if err := primaryDB.QueryRowContext(ctx, `SELECT disabled,epoch,device_epoch FROM public.accounts WHERE discord_id=$1`, tokenReplaceAccount).Scan(&disabledBefore, &accountEpochBefore, &deviceEpochBefore); err != nil {
		t.Fatalf("snapshot token account row: %v", err)
	}
	readTokenRows := func() []string {
		t.Helper()
		rows, err := primaryDB.QueryContext(ctx, `SELECT encode(token_digest,'hex'),kind,slot,expires_at FROM public.v2_tokens WHERE account_id=$1 ORDER BY token_digest`, tokenReplaceAccount)
		if err != nil {
			t.Fatalf("query token index snapshot: %v", err)
		}
		defer rows.Close()
		var digests []string
		for rows.Next() {
			var digest string
			var kind, slot int16
			var expires time.Time
			if err := rows.Scan(&digest, &kind, &slot, &expires); err != nil {
				t.Fatalf("read token index snapshot: %v", err)
			}
			digests = append(digests, fmt.Sprintf("%s:%d:%d:%s", digest, kind, slot, expires.UTC().Format(time.RFC3339Nano)))
		}
		if err := rows.Err(); err != nil {
			t.Fatalf("finish token index snapshot: %v", err)
		}
		return digests
	}
	tokenRowsBefore := readTokenRows()
	if len(tokenRowsBefore) != 2 {
		t.Fatalf("token replacement fixture has %d index rows, want access and refresh", len(tokenRowsBefore))
	}
	var oldAccessDigest string
	if err := primaryDB.QueryRowContext(ctx, `SELECT encode(token_digest,'hex') FROM public.v2_tokens WHERE account_id=$1 AND kind=1 ORDER BY slot LIMIT 1`, tokenReplaceAccount).Scan(&oldAccessDigest); err != nil {
		t.Fatalf("read token digest for scoped delete trigger: %v", err)
	}
	const tokenDeleteSequence = "motchi_test_v2_token_delete_reached"
	const tokenDeleteTrigger = "motchi_test_skip_v2_token_delete"
	dropTokenDeleteTrigger := func() error {
		dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS `+tokenDeleteTrigger+` ON public.v2_tokens`); err != nil {
			return err
		}
		if _, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.motchi_test_skip_v2_token_delete()`); err != nil {
			return err
		}
		_, err := primaryDB.ExecContext(dropCtx, `DROP SEQUENCE IF EXISTS public.`+tokenDeleteSequence)
		return err
	}
	t.Cleanup(func() {
		if err := dropTokenDeleteTrigger(); err != nil {
			t.Errorf("drop scoped token DELETE trigger during cleanup: %v", err)
		}
	})
	if _, err := primaryDB.ExecContext(ctx, `CREATE SEQUENCE public.`+tokenDeleteSequence); err != nil {
		t.Fatal("create token DELETE reached sentinel sequence")
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE FUNCTION public.motchi_test_skip_v2_token_delete() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path=pg_catalog,public AS $$ BEGIN IF encode(OLD.token_digest,'hex')=TG_ARGV[0] THEN PERFORM nextval('public.`+tokenDeleteSequence+`'); RETURN NULL; END IF; RETURN OLD; END $$`); err != nil {
		t.Fatal("create digest-scoped token DELETE trigger function")
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE TRIGGER `+tokenDeleteTrigger+` BEFORE DELETE ON public.v2_tokens FOR EACH ROW EXECUTE FUNCTION public.motchi_test_skip_v2_token_delete('`+oldAccessDigest+`')`); err != nil {
		t.Fatal("create digest-scoped token DELETE trigger")
	}
	tokenReplaceAllow := svc.DiscordAudit{At: time.Now().UTC(), Actor: positiveTokenAudit.Actor, Subject: tokenReplaceSubject,
		Action: tokenReplaceAction, Outcome: "allow", Reason: "trigger_suppressed_delete"}
	err = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		account, err := tx.Account(tokenReplaceAccount, false)
		if err != nil || account == nil {
			return errors.New("token replacement account could not be loaded")
		}
		// Retire every token without a replacement: a same-slot replacement would
		// already collide with the stale row on the unique slot constraint.
		for i := range account.Access {
			account.Access[i] = svc.V2Token{}
		}
		account.Refresh = svc.V2Refresh{}
		return tx.Audit(tokenReplaceAllow)
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("suppressed token DELETE did not use the durable-write failure category: %v", err)
	}
	var deleteReached bool
	if err := primaryDB.QueryRowContext(ctx, `SELECT is_called FROM public.`+tokenDeleteSequence).Scan(&deleteReached); err != nil || !deleteReached {
		t.Fatalf("token DELETE trigger was not reached: is_called=%t err=%v", deleteReached, err)
	}
	if store.Ready(ctx) || !store.AdmissionClosed() {
		t.Fatal("token DELETE mismatch did not leave admission in the existing closed failure state")
	}
	var tokenStateAfter []byte
	if err := primaryDB.QueryRowContext(ctx, `SELECT state FROM public.v2_accounts WHERE account_id=$1`, tokenReplaceAccount).Scan(&tokenStateAfter); err != nil || !bytes.Equal(tokenStateBefore, tokenStateAfter) {
		t.Fatalf("failed token replacement changed account state: err=%v", err)
	}
	var disabledAfter bool
	var accountEpochAfter, deviceEpochAfter int64
	if err := primaryDB.QueryRowContext(ctx, `SELECT disabled,epoch,device_epoch FROM public.accounts WHERE discord_id=$1`, tokenReplaceAccount).Scan(&disabledAfter, &accountEpochAfter, &deviceEpochAfter); err != nil || disabledAfter != disabledBefore || accountEpochAfter != accountEpochBefore || deviceEpochAfter != deviceEpochBefore {
		t.Fatalf("failed token replacement changed account row: before=(%t,%d,%d) after=(%t,%d,%d) err=%v", disabledBefore, accountEpochBefore, deviceEpochBefore, disabledAfter, accountEpochAfter, deviceEpochAfter, err)
	}
	if got := readTokenRows(); fmt.Sprint(got) != fmt.Sprint(tokenRowsBefore) {
		t.Fatalf("failed token replacement changed token index rows: before=%v after=%v", tokenRowsBefore, got)
	}
	if count := queryTokenReplaceAudit("trigger_suppressed_delete"); count != 0 {
		t.Fatalf("failed token replacement committed its allow audit: count=%d", count)
	}
	if err := dropTokenDeleteTrigger(); err != nil {
		t.Fatal("drop token DELETE trigger before restart")
	}
	restartStoreWithJournal("token DELETE returned-set mismatch")

	// An admin update on v2_tokens does not conflict with UpdateV2's row locks
	// (accounts, v2_accounts and devices). It commits before saveAccount issues
	// DELETE, so this deterministically changes one returned row without changing
	// the row count or blocking on a lock held by the service transaction.
	var originalExpiry time.Time
	if err := primaryDB.QueryRowContext(ctx, `SELECT expires_at FROM public.v2_tokens WHERE account_id=$1 AND kind=1 ORDER BY slot LIMIT 1`, tokenReplaceAccount).Scan(&originalExpiry); err != nil {
		t.Fatalf("read token expiry before concurrent-change regression: %v", err)
	}
	// Sentinel: a sequence advance survives the rollback and proves that this
	// case reached the DELETE rather than failing on an earlier write.
	if _, err := primaryDB.ExecContext(ctx, `CREATE SEQUENCE public.`+tokenDeleteSequence); err != nil {
		t.Fatal("create content-mismatch DELETE sentinel sequence")
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE FUNCTION public.motchi_test_skip_v2_token_delete() RETURNS trigger LANGUAGE plpgsql SECURITY DEFINER SET search_path=pg_catalog,public AS $$ BEGIN PERFORM nextval('public.`+tokenDeleteSequence+`'); RETURN OLD; END $$`); err != nil {
		t.Fatal("create content-mismatch DELETE sentinel function")
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE TRIGGER `+tokenDeleteTrigger+` BEFORE DELETE ON public.v2_tokens FOR EACH ROW EXECUTE FUNCTION public.motchi_test_skip_v2_token_delete()`); err != nil {
		t.Fatal("create content-mismatch DELETE sentinel trigger")
	}
	contentMismatchAllow := svc.DiscordAudit{At: time.Now().UTC(), Actor: positiveTokenAudit.Actor, Subject: tokenReplaceSubject,
		Action: tokenReplaceAction, Outcome: "allow", Reason: "changed_delete_content"}
	var callbackReached, adminUpdateCommitted bool
	err = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		account, err := tx.Account(tokenReplaceAccount, false)
		if err != nil || account == nil {
			return errors.New("token replacement account could not be loaded")
		}
		callbackReached = true
		result, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_tokens SET expires_at=expires_at+INTERVAL '1 microsecond' WHERE account_id=$1 AND token_digest=decode($2,'hex')`, tokenReplaceAccount, oldAccessDigest)
		if err != nil {
			return fmt.Errorf("change token expiry during UpdateV2 callback: %w", err)
		}
		updated, err := result.RowsAffected()
		if err != nil || updated != 1 {
			return fmt.Errorf("change token expiry updated %d rows: %v", updated, err)
		}
		adminUpdateCommitted = true
		for i := range account.Access {
			account.Access[i] = svc.V2Token{}
		}
		account.Refresh = svc.V2Refresh{}
		return tx.Audit(contentMismatchAllow)
	})
	if !callbackReached || !adminUpdateCommitted {
		t.Fatalf("content mismatch path did not reach token deletion: callback=%t admin_update=%t err=%v", callbackReached, adminUpdateCommitted, err)
	}
	if !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("same-count token DELETE content change was not rejected: %v", err)
	}
	deleteReached = false
	if err := primaryDB.QueryRowContext(ctx, `SELECT is_called FROM public.`+tokenDeleteSequence).Scan(&deleteReached); err != nil || !deleteReached {
		t.Fatalf("content-mismatch case did not reach token DELETE: is_called=%t err=%v", deleteReached, err)
	}
	if err := dropTokenDeleteTrigger(); err != nil {
		t.Fatal("drop content-mismatch DELETE sentinel")
	}
	if got := queryTokenReplaceAudit("changed_delete_content"); got != 0 {
		t.Fatalf("content-mismatch token replacement committed its allow audit: count=%d", got)
	}
	if got := readTokenRows(); len(got) != len(tokenRowsBefore) || fmt.Sprint(got) == fmt.Sprint(tokenRowsBefore) {
		t.Fatalf("concurrent expiry change was not retained outside the rolled-back service transaction: before=%v after=%v", tokenRowsBefore, got)
	}
	if _, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_tokens SET expires_at=$3 WHERE account_id=$1 AND token_digest=decode($2,'hex')`, tokenReplaceAccount, oldAccessDigest, originalExpiry); err != nil {
		t.Fatalf("restore token expiry after content-mismatch regression: %v", err)
	}
	if got := readTokenRows(); fmt.Sprint(got) != fmt.Sprint(tokenRowsBefore) {
		t.Fatalf("restore token index after content-mismatch regression: before=%v after=%v", tokenRowsBefore, got)
	}
	restartStoreWithJournal("token DELETE content mismatch")
	assertPanicDenial := func(label string, expected svc.DiscordAudit) {
		t.Helper()
		var committed int
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, expected.Action).Scan(&committed); err != nil || committed != 0 {
			t.Fatalf("%s: callback panic committed its staged denial: count=%d err=%v", label, committed, err)
		}
		entries, err := journal.EntriesContext(ctx)
		if err != nil || len(entries) != 1 || entries[0].DiscordAudit != expected || entries[0].ID == 0 {
			t.Fatalf("%s: panic denial was not durably preserved in the expected journal: entries=%+v err=%v", label, entries, err)
		}
		if store.Ready(ctx) {
			t.Fatalf("%s: callback panic left admission open", label)
		}
		visited := false
		if err := store.UpdateV2(ctx, func(svc.V2Transaction) error { visited = true; return nil }); !errors.Is(err, svc.ErrUnavailable) || visited {
			t.Fatalf("%s: closed admission accepted a later request: visited=%t err=%v", label, visited, err)
		}
	}
	panicDenial := func(action, reason string) svc.DiscordAudit {
		return svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("1", 32), Subject: strings.Repeat("2", 32),
			Action: action, Outcome: "deny", Reason: reason}
	}
	updatePanic := errors.New("injected UpdateV2 callback panic")
	updateDenial := panicDenial("qa.panic_update", "callback_panic")
	func() {
		defer func() {
			if recovered := recover(); recovered != updatePanic {
				t.Fatalf("UpdateV2 did not propagate the original callback panic: %v", recovered)
			}
		}()
		_ = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
			if err := tx.Audit(updateDenial); err != nil {
				return err
			}
			panic(updatePanic)
		})
		t.Fatal("UpdateV2 callback panic was swallowed")
	}()
	updateDenial.At = updateDenial.At.UTC().Truncate(time.Microsecond)
	assertPanicDenial("UpdateV2 panic", updateDenial)
	restartStoreWithJournal("UpdateV2 panic")

	updateNilDenial := panicDenial("qa.panic_nil_update", "callback_panic_nil")
	updateReturned, updateCaught := false, false
	func() {
		defer func() {
			if recovered := recover(); recovered != nil {
				t.Fatalf("UpdateV2 panic(nil) changed its recovered value under panicnil=1: %v", recovered)
			}
			updateCaught = true
		}()
		_ = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
			if err := tx.Audit(updateNilDenial); err != nil {
				return err
			}
			panic(nil)
		})
		updateReturned = true
	}()
	if updateReturned || !updateCaught {
		t.Fatal("UpdateV2 swallowed panic(nil) under GODEBUG=panicnil=1")
	}
	updateNilDenial.At = updateNilDenial.At.UTC().Truncate(time.Microsecond)
	assertPanicDenial("UpdateV2 panic(nil)", updateNilDenial)
	restartStoreWithJournal("UpdateV2 panic(nil)")

	discordPanic := errors.New("injected UpdateDiscord callback panic")
	discordDenial := panicDenial("qa.panic_discord", "callback_panic")
	func() {
		defer func() {
			if recovered := recover(); recovered != discordPanic {
				t.Fatalf("UpdateDiscord did not propagate the original callback panic: %v", recovered)
			}
		}()
		_ = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: "missing-panic-claim"}, func(_ *svc.DiscordClaim, tx svc.DiscordTransaction) error {
			if err := tx.Audit(discordDenial); err != nil {
				return err
			}
			panic(discordPanic)
		})
		t.Fatal("UpdateDiscord callback panic was swallowed")
	}()
	discordDenial.At = discordDenial.At.UTC().Truncate(time.Microsecond)
	assertPanicDenial("UpdateDiscord panic", discordDenial)
	restartStoreWithJournal("UpdateDiscord panic")

	discordNilDenial := panicDenial("qa.panic_nil_discord", "callback_panic_nil")
	discordReturned, discordCaught := false, false
	func() {
		defer func() {
			if recovered := recover(); recovered != nil {
				t.Fatalf("UpdateDiscord panic(nil) changed its recovered value under panicnil=1: %v", recovered)
			}
			discordCaught = true
		}()
		_ = store.UpdateDiscord(ctx, svc.DiscordSelector{ID: "missing-panic-nil-claim"}, func(_ *svc.DiscordClaim, tx svc.DiscordTransaction) error {
			if err := tx.Audit(discordNilDenial); err != nil {
				return err
			}
			panic(nil)
		})
		discordReturned = true
	}()
	if discordReturned || !discordCaught {
		t.Fatal("UpdateDiscord swallowed panic(nil) under GODEBUG=panicnil=1")
	}
	discordNilDenial.At = discordNilDenial.At.UTC().Truncate(time.Microsecond)
	assertPanicDenial("UpdateDiscord panic(nil)", discordNilDenial)
	restartStoreWithJournal("UpdateDiscord panic(nil)")

	makeDiscordClaim := func(id, state string) svc.DiscordClaim {
		t.Helper()
		now := time.Now().UTC().Truncate(time.Microsecond)
		claim := svc.DiscordClaim{Challenge: svc.Challenge{ID: id, State: state, ExpiresAt: now.Add(time.Minute)},
			Epoch: "qa-update-discord", Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
		if err := store.CreateDiscord(ctx, claim, now, 0); err != nil {
			t.Fatalf("create disposable UpdateDiscord claim: %v", err)
		}
		return claim
	}
	claimWriteFailure := makeDiscordClaim(strings.Repeat("a", 32), "qa-update-write-failure")
	claimWriteDenial := svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("1", 32), Subject: strings.Repeat("2", 32),
		Action: "qa.claim_update", Outcome: "deny", Reason: "write_failure"}
	const claimUpdateFailureFunction = `CREATE OR REPLACE FUNCTION public.motchi_test_fail_discord_claim_update() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
	IF NEW.claim_id = TG_ARGV[0] THEN
		RAISE EXCEPTION 'injected claim UPDATE failure' USING ERRCODE = 'P0001';
	END IF;
	RETURN NEW;
END
$$`
	const claimUpdateFailureTrigger = `motchi_test_fail_discord_claim_update`
	dropClaimUpdateFailureTrigger := func() error {
		dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS `+claimUpdateFailureTrigger+` ON public.v2_discord_claims`); err != nil {
			return err
		}
		_, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.motchi_test_fail_discord_claim_update()`)
		return err
	}
	t.Cleanup(func() {
		if err := dropClaimUpdateFailureTrigger(); err != nil {
			t.Errorf("drop claim UPDATE failure trigger during cleanup: %v", err)
		}
	})
	if _, err := primaryDB.ExecContext(ctx, claimUpdateFailureFunction); err != nil {
		t.Fatal("create disposable claim UPDATE failure function")
	}
	createClaimUpdateFailureTrigger := `CREATE TRIGGER ` + claimUpdateFailureTrigger + ` BEFORE UPDATE ON public.v2_discord_claims FOR EACH ROW EXECUTE FUNCTION public.motchi_test_fail_discord_claim_update('` + claimWriteFailure.ID + `')`
	if _, err := primaryDB.ExecContext(ctx, createClaimUpdateFailureTrigger); err != nil {
		t.Fatal("create claim-scoped UPDATE failure trigger")
	}
	if err := store.UpdateDiscord(ctx, svc.DiscordSelector{ID: claimWriteFailure.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Phase = svc.DiscordTerminal
		return tx.Audit(claimWriteDenial)
	}); !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("claim UPDATE failure did not report proven rollback: %v", err)
	}
	claimWriteDenial.At = claimWriteDenial.At.UTC().Truncate(time.Microsecond)
	if got, err := journal.EntriesContext(ctx); err != nil || len(got) != 1 || got[0].DiscordAudit != claimWriteDenial || got[0].ID == 0 {
		t.Fatalf("claim UPDATE failure did not preserve its staged denial: entries=%+v err=%v", got, err)
	}
	if store.Ready(ctx) {
		t.Fatal("claim UPDATE failure left durable admission open")
	}
	var deniedRows int
	if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, claimWriteDenial.Action).Scan(&deniedRows); err != nil || deniedRows != 0 {
		t.Fatalf("rolled-back claim UPDATE wrote the denial to primary audit: count=%d err=%v", deniedRows, err)
	}
	if err := dropClaimUpdateFailureTrigger(); err != nil {
		t.Fatal("drop claim UPDATE failure trigger before restart")
	}
	restartStoreWithJournal("UpdateDiscord claim UPDATE failure")

	claimZeroRows := makeDiscordClaim(strings.Repeat("b", 32), "qa-update-zero-rows")
	const zeroRowsFunction = `CREATE OR REPLACE FUNCTION public.motchi_test_skip_discord_claim_update() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
	IF NEW.claim_id = TG_ARGV[0] THEN
		RETURN NULL;
	END IF;
	RETURN NEW;
END
$$`
	const zeroRowsTrigger = `motchi_test_skip_discord_claim_update`
	dropZeroRowsTrigger := func() error {
		dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS `+zeroRowsTrigger+` ON public.v2_discord_claims`); err != nil {
			return err
		}
		_, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.motchi_test_skip_discord_claim_update()`)
		return err
	}
	t.Cleanup(func() {
		if err := dropZeroRowsTrigger(); err != nil {
			t.Errorf("drop zero-row claim UPDATE trigger during cleanup: %v", err)
		}
	})
	if _, err := primaryDB.ExecContext(ctx, zeroRowsFunction); err != nil {
		t.Fatal("create disposable zero-row claim UPDATE function")
	}
	createZeroRowsTrigger := `CREATE TRIGGER ` + zeroRowsTrigger + ` BEFORE UPDATE ON public.v2_discord_claims FOR EACH ROW EXECUTE FUNCTION public.motchi_test_skip_discord_claim_update('` + claimZeroRows.ID + `')`
	if _, err := primaryDB.ExecContext(ctx, createZeroRowsTrigger); err != nil {
		t.Fatal("create claim-scoped zero-row UPDATE trigger")
	}
	zeroRowsDenial := svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("3", 32), Subject: strings.Repeat("4", 32),
		Action: "qa.claim_zero_rows", Outcome: "deny", Reason: "must_preserve"}
	zeroRowsAllow := svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("3", 32), Subject: strings.Repeat("4", 32),
		Action: "qa.claim_zero_rows_allow", Outcome: "allow", Reason: "must_rollback"}
	if err := store.UpdateDiscord(ctx, svc.DiscordSelector{ID: claimZeroRows.ID}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		claim.Phase = svc.DiscordTerminal
		if err := tx.Audit(zeroRowsDenial); err != nil {
			return err
		}
		return tx.Audit(zeroRowsAllow)
	}); !errors.Is(err, svc.ErrV2NotCommitted) {
		t.Fatalf("zero-row claim UPDATE did not fail closed: %v", err)
	}
	zeroRowsDenial.At = zeroRowsDenial.At.UTC().Truncate(time.Microsecond)
	if got, err := journal.EntriesContext(ctx); err != nil || len(got) != 1 || got[0].DiscordAudit != zeroRowsDenial || got[0].ID == 0 {
		t.Fatalf("zero-row claim UPDATE did not journal only its staged denial: entries=%+v err=%v", got, err)
	}
	if store.Ready(ctx) {
		t.Fatal("zero-row claim UPDATE left durable admission open")
	}
	for _, record := range []svc.DiscordAudit{zeroRowsDenial, zeroRowsAllow} {
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, record.Action).Scan(&deniedRows); err != nil || deniedRows != 0 {
			t.Fatalf("zero-row claim UPDATE committed staged audit %q: count=%d err=%v", record.Action, deniedRows, err)
		}
	}
	if got, err := journal.EntriesContext(ctx); err != nil || len(got) != 1 || got[0].DiscordAudit.Action != zeroRowsDenial.Action {
		t.Fatalf("zero-row claim UPDATE journal contains a non-denial or unexpected event: entries=%+v err=%v", got, err)
	}
	if err := dropZeroRowsTrigger(); err != nil {
		t.Fatal("drop zero-row claim UPDATE trigger before restart")
	}
	restartStoreWithJournal("UpdateDiscord zero-row claim UPDATE")
	if err := store.Close(ctx); err != nil {
		t.Fatal("close durable service before restart")
	}

	journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("reopen denial journal")
	}
	journals = append(journals, journal)
	store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
	if err != nil {
		t.Fatalf("recreate durable store after restart: %v", err)
	}
	if err := store.RequireInventoryPin(pin); err != nil {
		t.Fatalf("require the same inventory pin after restart: %v", err)
	}
	if err := store.Initialize(ctx); err != nil {
		var primaryAudit, checkpointAudit int64
		_ = primaryDB.QueryRowContext(ctx, `SELECT sequence FROM public.v2_audit_checkpoint WHERE singleton`).Scan(&primaryAudit)
		current, checkpointErr := checkpointStore.LoadProtected(ctx)
		checkpointAudit = int64(current.Audit.Head.Sequence)
		t.Fatalf("service restart did not reconcile pinned durable state: %v (primary sequence=%d protected sequence=%d checkpoint error=%v)", err, primaryAudit, checkpointAudit, checkpointErr)
	}
	denial := svc.DiscordAudit{At: time.Now().UTC(), Actor: strings.Repeat("e", 32), Subject: strings.Repeat("f", 32),
		Action: "qa.failure", Outcome: "deny", Reason: "simulated_rollback"}
	err = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		if err := tx.Audit(denial); err != nil {
			return err
		}
		return errors.New("simulate an interrupted primary transaction")
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) || store.Ready(ctx) {
		t.Fatal("uncommitted denial did not fence the running process")
	}
	if err := journal.Close(); err != nil {
		t.Fatal("close journal with recoverable denial")
	}
	journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("reopen journal for reconciliation")
	}
	journals = append(journals, journal)
	store, err = svc.NewPostgresV2Store(primaryRuntimeDB, checkpointStore, journal)
	if err != nil || store.RequireInventoryPin(pin) != nil || store.Initialize(ctx) != nil || !store.Ready(ctx) {
		t.Fatal("restart did not reconcile and retire the staged denial")
	}
	entries, err := journal.EntriesContext(ctx)
	if err != nil || len(entries) != 0 {
		t.Fatal("recovered denial journal was not durably retired")
	}
	protected, err = checkpointStore.LoadProtected(ctx)
	if err != nil || protected.InventoryPin != pin || protected.Audit.Head.Sequence < 3 || protected.Journal.Generation < 1 {
		t.Fatal("separate checkpoint did not retain the release pin and recovered audit floor")
	}

	claimInsertNow := time.Now().UTC().Truncate(time.Microsecond)
	claimInsert := svc.DiscordClaim{Challenge: svc.Challenge{ID: strings.Repeat("c", 32), State: "qa-insert-zero-rows", ExpiresAt: claimInsertNow.Add(time.Minute)},
		Epoch: "qa-insert-zero-rows", Phase: svc.DiscordUnbound, MonoUntil: time.Hour}
	const claimInsertFunction = `CREATE OR REPLACE FUNCTION public.motchi_test_skip_discord_claim_insert() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
	IF NEW.claim_id = TG_ARGV[0] THEN
		RETURN NULL;
	END IF;
	RETURN NEW;
END
$$`
	const claimInsertTrigger = `motchi_test_skip_discord_claim_insert`
	dropClaimInsertTrigger := func() error {
		dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS `+claimInsertTrigger+` ON public.v2_discord_claims`); err != nil {
			return err
		}
		_, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.motchi_test_skip_discord_claim_insert()`)
		return err
	}
	t.Cleanup(func() {
		if err := dropClaimInsertTrigger(); err != nil {
			t.Errorf("drop zero-row claim INSERT trigger during cleanup: %v", err)
		}
	})
	if _, err := primaryDB.ExecContext(ctx, claimInsertFunction); err != nil {
		t.Fatal("create zero-row claim INSERT function")
	}
	createClaimInsertTrigger := `CREATE TRIGGER ` + claimInsertTrigger + ` BEFORE INSERT ON public.v2_discord_claims FOR EACH ROW EXECUTE FUNCTION public.motchi_test_skip_discord_claim_insert('` + claimInsert.ID + `')`
	if _, err := primaryDB.ExecContext(ctx, createClaimInsertTrigger); err != nil {
		t.Fatal("create claim-scoped zero-row INSERT trigger")
	}
	if err := store.CreateDiscord(ctx, claimInsert, claimInsertNow, 0); !errors.Is(err, svc.ErrConflict) {
		t.Fatalf("zero-row claim INSERT did not return the existing conflict category: %v", err)
	}
	var rows int
	if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_discord_claims WHERE claim_id=$1`, claimInsert.ID).Scan(&rows); err != nil || rows != 0 {
		t.Fatalf("zero-row claim INSERT unexpectedly created a claim: count=%d err=%v", rows, err)
	}
	claimInsertHash := sha256.Sum256([]byte("motchi.v2.internal:" + claimInsert.ID))
	claimInsertSubject := fmt.Sprintf("%x", claimInsertHash[:16])
	if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.challenge' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='created' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, claimInsertSubject).Scan(&rows); err != nil || rows != 0 {
		t.Fatalf("zero-row claim INSERT committed its success audit: count=%d err=%v", rows, err)
	}
	if !store.Ready(ctx) {
		t.Fatal("claim INSERT failure changed its existing admission behavior")
	}
	if err := dropClaimInsertTrigger(); err != nil {
		t.Fatal("drop zero-row claim INSERT trigger before restart")
	}
	// Positive control: the same audit query must find the row of an unsuppressed creation.
	if err := store.CreateDiscord(ctx, claimInsert, claimInsertNow, 0); err != nil {
		t.Fatalf("claim INSERT after trigger removal failed: %v", err)
	}
	if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'='discord.challenge' AND convert_from(event_body,'UTF8')::jsonb->>'Outcome'='allow' AND convert_from(event_body,'UTF8')::jsonb->>'Reason'='created' AND convert_from(event_body,'UTF8')::jsonb->>'Subject'=$1`, claimInsertSubject).Scan(&rows); err != nil || rows != 1 {
		t.Fatalf("claim success audit query does not match a committed creation: count=%d err=%v", rows, err)
	}

	acceptedBefore := time.Time{}
	if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedBefore); err != nil {
		t.Fatal("read accepted-time floor before zero-row accepted-time UPDATE")
	}
	const acceptedUpdateFunction = `CREATE OR REPLACE FUNCTION public.motchi_test_skip_accepted_time_update() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
	RETURN NULL;
END
$$`
	const acceptedUpdateTrigger = `motchi_test_skip_accepted_time_update`
	dropAcceptedUpdateTrigger := func() error {
		dropCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if _, err := primaryDB.ExecContext(dropCtx, `DROP TRIGGER IF EXISTS `+acceptedUpdateTrigger+` ON public.v2_service_state`); err != nil {
			return err
		}
		_, err := primaryDB.ExecContext(dropCtx, `DROP FUNCTION IF EXISTS public.motchi_test_skip_accepted_time_update()`)
		return err
	}
	t.Cleanup(func() {
		if err := dropAcceptedUpdateTrigger(); err != nil {
			t.Errorf("drop zero-row accepted-time UPDATE trigger during cleanup: %v", err)
		}
	})
	if _, err := primaryDB.ExecContext(ctx, acceptedUpdateFunction); err != nil {
		t.Fatal("create zero-row accepted-time UPDATE function")
	}
	if _, err := primaryDB.ExecContext(ctx, `CREATE TRIGGER `+acceptedUpdateTrigger+` BEFORE UPDATE ON public.v2_service_state FOR EACH ROW WHEN (OLD.singleton IS TRUE) EXECUTE FUNCTION public.motchi_test_skip_accepted_time_update()`); err != nil {
		t.Fatal("create row-scoped accepted-time UPDATE trigger")
	}
	acceptedAt := time.Now().UTC().Add(time.Minute).Truncate(time.Microsecond)
	acceptedDenial := svc.DiscordAudit{At: acceptedAt, Actor: strings.Repeat("5", 32), Subject: strings.Repeat("6", 32),
		Action: "qa.accepted_time_zero_rows", Outcome: "deny", Reason: "preserve"}
	acceptedAllow := svc.DiscordAudit{At: acceptedAt, Actor: strings.Repeat("5", 32), Subject: strings.Repeat("6", 32),
		Action: "qa.accepted_time_zero_rows_allow", Outcome: "allow", Reason: "must_rollback"}
	err = store.UpdateV2(ctx, func(tx svc.V2Transaction) error {
		if err := tx.AcceptTime(svc.V2Time{Lower: acceptedAt, Upper: acceptedAt, Epoch: "qa-s07c"}); err != nil {
			return err
		}
		if err := tx.Audit(acceptedDenial); err != nil {
			return err
		}
		return tx.Audit(acceptedAllow)
	})
	if !errors.Is(err, svc.ErrV2NotCommitted) || store.Ready(ctx) {
		t.Fatalf("zero-row accepted-time UPDATE did not fail closed: err=%v ready=%t", err, store.Ready(ctx))
	}
	acceptedDenial.At = acceptedDenial.At.UTC().Truncate(time.Microsecond)
	if got, err := journal.EntriesContext(ctx); err != nil || len(got) != 1 || got[0].DiscordAudit != acceptedDenial || got[0].ID == 0 {
		t.Fatalf("zero-row accepted-time UPDATE did not preserve only its denial: entries=%+v err=%v", got, err)
	}
	if err := primaryDB.QueryRowContext(ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&acceptedAt); err != nil || !acceptedAt.Equal(acceptedBefore) {
		t.Fatalf("zero-row accepted-time UPDATE changed the durable floor: before=%s after=%s err=%v", acceptedBefore, acceptedAt, err)
	}
	for _, record := range []svc.DiscordAudit{acceptedDenial, acceptedAllow} {
		if err := primaryDB.QueryRowContext(ctx, `SELECT count(*) FROM public.v2_audit_events WHERE convert_from(event_body,'UTF8')::jsonb->>'Action'=$1`, record.Action).Scan(&rows); err != nil || rows != 0 {
			t.Fatalf("zero-row accepted-time UPDATE committed audit %q: count=%d err=%v", record.Action, rows, err)
		}
	}
	if err := dropAcceptedUpdateTrigger(); err != nil {
		t.Fatal("drop zero-row accepted-time UPDATE trigger before restart")
	}
	restartStoreWithJournal("UpdateV2 zero-row accepted-time UPDATE")
	if err := store.Close(ctx); err != nil {
		t.Fatal("close service before simulated restore")
	}
	if _, err := primaryDB.ExecContext(ctx, `TRUNCATE public.v2_audit_events`); err != nil {
		t.Fatal("simulate restoring the primary audit image")
	}
	if _, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_audit_checkpoint SET sequence=0,event_id=0,event_hash=decode(repeat('00',32),'hex') WHERE singleton`); err != nil {
		t.Fatal("restore the primary audit anchor")
	}
	if _, err := primaryDB.ExecContext(ctx, `UPDATE public.v2_service_state SET accepted_at='0001-01-01 00:00:00+00',reconciled=false WHERE singleton`); err != nil {
		t.Fatal("restore the primary accepted-time state")
	}
	journal, err = svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatal("reopen denial journal after restore simulation")
	}
	journals = append(journals, journal)
	store, err = svc.NewPostgresV2Store(primaryDB, checkpointStore, journal)
	if err != nil || store.RequireInventoryPin(pin) != nil {
		t.Fatal("create service for primary-only restore check")
	}
	if err := store.Initialize(ctx); err == nil || store.Ready(ctx) {
		t.Fatal("primary-only restore rewound the independent audit checkpoint without failing closed")
	}
	_ = journal.Close()
}

func durableServiceConfigValues(t *testing.T, ca, cert, key string, primary, checkpoint localPostgres, journalPath, inventoryDir, pin string) map[string]string {
	t.Helper()
	publicPort := unusedLoopbackPort(t)
	internalPort := unusedLoopbackPort(t)
	for internalPort == publicPort {
		internalPort = unusedLoopbackPort(t)
	}
	spool := filepath.Join(t.TempDir(), "spool")
	if err := os.Mkdir(spool, 0700); err != nil {
		t.Fatal("create private CLI spool directory")
	}
	return map[string]string{
		"MOTCHI_ENV": "test", "MOTCHI_PUBLIC_URL": "https://localhost",
		"DISCORD_REDIRECT_URI": "https://localhost/v2/sessions/discord/callback",
		"MOTCHI_PROOF_ISSUER":  "qa.motchi", "MOTCHI_PROOF_AUDIENCE": "qa.native.client",
		"DISCORD_CLIENT_ID": "9002", "DISCORD_CLIENT_SECRET": "disposable-secret",
		"DISCORD_BOT_TOKEN": "disposable-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"POSTGRES_HOST": "127.0.0.1", "POSTGRES_PORT": fmt.Sprint(primary.port), "POSTGRES_DB": "postgres",
		"POSTGRES_USER": "motchi_primary_runtime", "POSTGRES_PASSWORD": primary.runtimePassword, "POSTGRES_TLS_ROOT_CA": ca,
		"CHECKPOINT_POSTGRES_HOST": "127.0.0.1", "CHECKPOINT_POSTGRES_PORT": fmt.Sprint(checkpoint.port), "CHECKPOINT_POSTGRES_DB": "postgres",
		"CHECKPOINT_POSTGRES_USER": "motchi_checkpoint_runtime", "CHECKPOINT_POSTGRES_PASSWORD": checkpoint.runtimePassword,
		"CHECKPOINT_POSTGRES_TLS_ROOT_CA": ca, "MOTCHI_AUDIT_JOURNAL": journalPath, "MOTCHI_SPOOL_DIR": spool,
		"MOTCHI_RELEASE_INVENTORY_DIR": inventoryDir, "MOTCHI_RELEASE_INDEX_SHA256": pin,
		"MOTCHI_BIND_PUBLIC":   fmt.Sprintf("127.0.0.1:%d", publicPort),
		"MOTCHI_BIND_INTERNAL": fmt.Sprintf("127.0.0.1:%d", internalPort),
		"MOTCHI_TLS_CERT_FILE": cert, "MOTCHI_TLS_KEY_FILE": key, "MOTCHI_V2_BINDING_KEY": strings.Repeat("3", 64),
	}
}

func runDurableServiceProcess(t *testing.T, executable string, values map[string]string) {
	t.Helper()
	if !filepath.IsAbs(executable) {
		t.Fatal("MOTCHI_SVC_TEST_EXE must be an absolute path")
	}
	if info, err := os.Stat(executable); err != nil || !info.Mode().IsRegular() {
		t.Fatal("MOTCHI_SVC_TEST_EXE is not a regular file")
	}
	envPath := filepath.Join(t.TempDir(), "service.env")
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	var content strings.Builder
	for _, key := range keys {
		fmt.Fprintf(&content, "%s=%s\n", key, values[key])
	}
	if err := os.WriteFile(envPath, []byte(content.String()), 0600); err != nil {
		t.Fatal("write disposable CLI environment file")
	}

	command := exec.Command(executable, "serve")
	command.Env = sanitizedCLIEnvironment(envPath)
	prepareServiceProcess(command)
	diagnostic := &boundedServiceDiagnostic{limit: 4096}
	command.Stdout, command.Stderr = diagnostic, diagnostic
	if err := command.Start(); err != nil {
		t.Fatal("start durable svc serve command")
	}
	done := make(chan error, 1)
	go func() { done <- command.Wait() }()
	finished := false
	defer func() {
		if finished {
			return
		}
		_ = interruptServiceProcess(command)
		select {
		case <-done:
		case <-time.After(2 * time.Second):
			_ = command.Process.Kill()
			<-done
		}
	}()

	internalBind := values["MOTCHI_BIND_INTERNAL"]
	client := &http.Client{Timeout: 500 * time.Millisecond, Transport: &http.Transport{Proxy: nil}}
	ready := false
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		select {
		case err := <-done:
			finished = true
			detail := diagnostic.redacted(values, envPath)
			if detail != "" {
				t.Fatalf("durable svc serve exited before becoming ready: %v (%s)", err, detail)
			}
			t.Fatalf("durable svc serve exited before becoming ready: %v", err)
		default:
		}
		response, requestErr := client.Get("http://" + internalBind + "/readyz")
		if requestErr == nil {
			_, _ = io.Copy(io.Discard, response.Body)
			_ = response.Body.Close()
			if response.StatusCode == http.StatusOK {
				ready = true
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
	}
	if !ready {
		t.Fatal("durable svc serve did not reach internal readiness")
	}
	response, err := client.Get("http://" + internalBind + "/livez")
	if err != nil {
		t.Fatal("durable svc live health request failed")
	}
	_, _ = io.Copy(io.Discard, response.Body)
	_ = response.Body.Close()
	if response.StatusCode != http.StatusOK {
		t.Fatal("durable svc live health request was not successful")
	}
	if err := interruptServiceProcess(command); err != nil {
		t.Fatal("send graceful service stop signal")
	}
	select {
	case err := <-done:
		finished = true
		if err != nil {
			t.Fatal("durable svc serve did not shut down cleanly")
		}
	case <-time.After(5 * time.Second):
		t.Fatal("durable svc serve shutdown exceeded five seconds")
	}
}

type boundedServiceDiagnostic struct {
	mu sync.Mutex
	bytes.Buffer
	limit int
}

func (d *boundedServiceDiagnostic) Write(p []byte) (int, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	n := len(p)
	remaining := d.limit - d.Len()
	if remaining > 0 {
		if n > remaining {
			p = p[:remaining]
		}
		_, _ = d.Buffer.Write(p)
	}
	return n, nil
}

func (d *boundedServiceDiagnostic) redacted(values map[string]string, envPath string) string {
	d.mu.Lock()
	defer d.mu.Unlock()
	text := d.String()
	for key, value := range values {
		if value != "" && (strings.Contains(key, "PASSWORD") || strings.Contains(key, "SECRET") || strings.Contains(key, "TOKEN") || strings.Contains(key, "BINDING_KEY") || strings.Contains(key, "TLS_ROOT_CA") || strings.HasSuffix(key, "_FILE") || strings.HasSuffix(key, "_DIR") || strings.Contains(key, "JOURNAL")) {
			text = strings.ReplaceAll(text, value, "[redacted]")
		}
	}
	text = strings.ReplaceAll(text, envPath, "[external-config]")
	return strings.TrimSpace(text)
}

func sanitizedCLIEnvironment(envPath string) []string {
	env := []string{"MOTCHI_ENV_FILE=" + envPath}
	for _, name := range []string{"PATH", "SystemRoot", "WINDIR", "TEMP", "TMP"} {
		if value := os.Getenv(name); value != "" {
			env = append(env, name+"="+value)
		}
	}
	return env
}

type localPostgres struct {
	bin, data       string
	port            int
	password        string
	runtimePassword string
}

func startPGCluster(t *testing.T, ctx context.Context, bin, data, ca, cert, key string) localPostgres {
	t.Helper()
	for _, tool := range []string{"initdb.exe", "pg_ctl.exe", "postgres.exe"} {
		if info, err := os.Stat(filepath.Join(bin, tool)); err != nil || !info.Mode().IsRegular() {
			t.Fatalf("missing qualified PostgreSQL tool %s", tool)
		}
	}
	if err := os.MkdirAll(data, 0700); err != nil {
		t.Fatal("create separate local PostgreSQL data root")
	}
	password := randomQAPassword(t)
	passwordFile := filepath.Join(filepath.Dir(data), filepath.Base(data)+".init-password")
	if err := os.WriteFile(passwordFile, []byte(password+"\n"), 0600); err != nil {
		t.Fatal("write disposable PostgreSQL bootstrap file")
	}
	if err := runPGTool(ctx, bin, "initdb.exe", "-D", data, "-U", "postgres", "--pwfile="+passwordFile,
		"--auth-local=trust", "--auth-host=scram-sha-256", "--encoding=UTF8", "--no-locale"); err != nil {
		t.Fatalf("initialize isolated PostgreSQL cluster: %v", err)
	}
	if err := os.Remove(passwordFile); err != nil {
		t.Fatal("remove disposable PostgreSQL bootstrap password file")
	}
	port := unusedLoopbackPort(t)
	config := []string{
		"listen_addresses = '127.0.0.1'", fmt.Sprintf("port = %d", port), "ssl = on", "ssl_min_protocol_version = 'TLSv1.2'",
		"ssl_cert_file = " + pgQuote(cert), "ssl_key_file = " + pgQuote(key), "ssl_ca_file = " + pgQuote(ca),
		"password_encryption = 'scram-sha-256'", "max_connections = 32",
	}
	if err := os.WriteFile(filepath.Join(data, "postgresql.conf"), []byte(strings.Join(config, "\n")+"\n"), 0600); err != nil {
		t.Fatal("write isolated PostgreSQL configuration")
	}
	if err := os.WriteFile(filepath.Join(data, "pg_hba.conf"), []byte("hostssl all all 127.0.0.1/32 scram-sha-256\n"), 0600); err != nil {
		t.Fatal("write loopback-only PostgreSQL host policy")
	}
	logFile := filepath.Join(data, "postgres.log")
	if err := runPGTool(ctx, bin, "pg_ctl.exe", "-D", data, "-l", logFile, "-o", fmt.Sprintf("-h 127.0.0.1 -p %d", port), "-w", "start"); err != nil {
		t.Fatalf("start isolated PostgreSQL cluster: %v", err)
	}
	t.Cleanup(func() {
		stopCtx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
		defer cancel()
		if err := runPGTool(stopCtx, bin, "pg_ctl.exe", "-D", data, "-m", "fast", "-w", "stop"); err != nil {
			t.Errorf("stop disposable PostgreSQL cluster: %v", err)
			return
		}
		status, err := runPGToolExitCode(stopCtx, bin, "pg_ctl.exe", "-D", data, "status")
		if err != nil {
			t.Errorf("check disposable PostgreSQL status after stop: %v", err)
			return
		}
		switch status {
		case 0:
			t.Error("disposable PostgreSQL cluster remained running after stop")
		case 3:
			// pg_ctl documents exit status 3 as a stopped server.
		default:
			t.Errorf("pg_ctl status returned unexpected exit status %d after stop", status)
		}
	})
	return localPostgres{bin: bin, data: data, port: port, password: password, runtimePassword: randomQAPassword(t)}
}

func (p localPostgres) endpoint(ca, database, user string) svc.PostgresEndpoint {
	password := p.password
	if user == "motchi_checkpoint_runtime" || user == "motchi_primary_runtime" {
		password = p.runtimePassword
	}
	return svc.PostgresEndpoint{Host: "127.0.0.1", Port: p.port, Database: database, User: user, Password: password, TLSRootCA: ca}
}

func openPGDatabase(t *testing.T, ctx context.Context, endpoint svc.PostgresEndpoint) *sql.DB {
	t.Helper()
	db, err := svc.OpenPostgresDatabase(ctx, endpoint, "s07-local-integration")
	if err != nil {
		t.Fatalf("open TLS-verified local PostgreSQL connection as %s", endpoint.User)
	}
	t.Cleanup(func() { _ = db.Close() })
	return db
}

func runPGTool(ctx context.Context, bin, executable string, args ...string) error {
	status, err := runPGToolExitCode(ctx, bin, executable, args...)
	if err != nil {
		return err
	}
	if status != 0 {
		return fmt.Errorf("%s exited with status %d", executable, status)
	}
	return nil
}

func runPGToolExitCode(ctx context.Context, bin, executable string, args ...string) (int, error) {
	command := exec.CommandContext(ctx, filepath.Join(bin, executable), args...)
	sink, err := os.OpenFile(os.DevNull, os.O_WRONLY, 0)
	if err != nil {
		return -1, fmt.Errorf("%s output sink unavailable", executable)
	}
	defer sink.Close()
	command.Stdout, command.Stderr = sink, sink
	err = command.Run()
	if err == nil {
		return 0, nil
	}
	var exitErr *exec.ExitError
	if errors.As(err, &exitErr) {
		return exitErr.ExitCode(), nil
	}
	return -1, fmt.Errorf("%s failed: %w", executable, err)
}

func unusedLoopbackPort(t *testing.T) int {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal("reserve an isolated loopback port")
	}
	port := listener.Addr().(*net.TCPAddr).Port
	_ = listener.Close()
	return port
}

func makePGCertificate(t *testing.T) (caPath, certPath, keyPath string) {
	t.Helper()
	dir := t.TempDir()
	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal("generate disposable CA key")
	}
	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	now := time.Now().UTC()
	caTemplate := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: "Motchi local PostgreSQL QA CA"},
		NotBefore: now.Add(-time.Hour), NotAfter: now.Add(24 * time.Hour), IsCA: true, BasicConstraintsValid: true,
		KeyUsage: x509.KeyUsageCertSign | x509.KeyUsageCRLSign | x509.KeyUsageDigitalSignature}
	caDER, err := x509.CreateCertificate(rand.Reader, caTemplate, caTemplate, &caKey.PublicKey, caKey)
	if err != nil {
		t.Fatal("create disposable test CA")
	}
	serverKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal("generate disposable PostgreSQL certificate key")
	}
	serverSerial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	serverTemplate := &x509.Certificate{SerialNumber: serverSerial, Subject: pkix.Name{CommonName: "localhost"},
		DNSNames: []string{"localhost"}, IPAddresses: []net.IP{net.ParseIP("127.0.0.1")}, NotBefore: now.Add(-time.Hour),
		NotAfter: now.Add(24 * time.Hour), KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth}}
	serverDER, err := x509.CreateCertificate(rand.Reader, serverTemplate, caTemplate, &serverKey.PublicKey, caKey)
	if err != nil {
		t.Fatal("create disposable PostgreSQL certificate")
	}
	caPath, certPath, keyPath = filepath.Join(dir, "ca.crt"), filepath.Join(dir, "server.crt"), filepath.Join(dir, "server.key")
	writePEMFile(t, caPath, "CERTIFICATE", caDER, 0600)
	writePEMFile(t, certPath, "CERTIFICATE", serverDER, 0600)
	privateKey, err := x509.MarshalPKCS8PrivateKey(serverKey)
	if err != nil {
		t.Fatal("encode disposable PostgreSQL private key")
	}
	writePEMFile(t, keyPath, "PRIVATE KEY", privateKey, 0600)
	return caPath, certPath, keyPath
}

func writePEMFile(t *testing.T, path, kind string, raw []byte, mode os.FileMode) {
	t.Helper()
	if err := os.WriteFile(path, pem.EncodeToMemory(&pem.Block{Type: kind, Bytes: raw}), mode); err != nil {
		t.Fatalf("write disposable PostgreSQL TLS file %s", filepath.Base(path))
	}
}

func pgQuote(path string) string {
	return "'" + strings.ReplaceAll(filepath.ToSlash(path), "'", "''") + "'"
}

func createGenesisJournal(t *testing.T, path string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		t.Fatal("create denial journal directory")
	}
	if err := os.WriteFile(path, nil, 0600); err != nil {
		t.Fatal("create empty denial journal")
	}
	header, err := json.Marshal(struct {
		Generation uint64 `json:"g"`
		Sequence   uint64 `json:"s"`
		EventID    uint64 `json:"e"`
		Digest     string `json:"d"`
	}{Digest: strings.Repeat("0", 64)})
	if err != nil || os.WriteFile(path+".head", header, 0600) != nil {
		t.Fatal("create denial journal genesis head")
	}
}

func bytes32(value byte) []byte {
	return bytes.Repeat([]byte{value}, 32)
}

func durableFlowConfig() svc.Config {
	return svc.Config{DiscordClientID: "1", DiscordClientSecret: "secret", DiscordBotToken: "bot",
		DiscordGuildID: "2", DiscordRoleCustomer: "3", DiscordRoleBetaTester: "4",
		DiscordRoleDeveloper: "5", DiscordRoleAdmin: "6", PublicURL: "https://motchi.example",
		DiscordRedirectURI: "https://motchi.example/v2/sessions/discord/callback",
		ProofIssuer:        "qa.motchi", ProofAudience: "qa.native.client", Environment: "test"}
}

func newDurableExpiringFlow(t *testing.T, repository svc.V2Repository) (*browserTest, *svc.DiscordV2, *testClaim) {
	h, flow, claim, _ := newDurableExpiringFlowWithSampleFailure(t, repository, false)
	return h, flow, claim
}

func newDurableMutableClockFlow(t *testing.T, repository svc.V2Repository) (*browserTest, *svc.DiscordV2, *testClaim, func(time.Duration)) {
	t.Helper()
	h := newBrowserTest(t, false)
	if err := h.flow.Close(t.Context()); err != nil {
		t.Fatal("close unused in-memory QA flow")
	}
	base := time.Now().UTC().Truncate(time.Second)
	var elapsed atomic.Int64
	clock := func() (time.Time, time.Time, time.Duration, bool) {
		d := time.Duration(elapsed.Load())
		return base.Add(d), base.Add(d), d, true
	}
	flow, err := svc.NewDiscordV2WithTime(h.cfg, repository, h.discord, h.transport, clock)
	if err != nil {
		t.Fatal("create durable DiscordV2 flow with mutable qualified clock")
	}
	h.flow = flow
	h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x2a)}}
	h.handler = h.server.Handler()
	claim := h.create("56789ABCDEFG", "HJKMNPQRSTVW")
	advance := func(d time.Duration) { elapsed.Store(int64(d)) }
	return h, flow, claim, advance
}

func newDurableExpiringFlowWithSampleFailure(t *testing.T, repository svc.V2Repository, failCleanupSample bool) (*browserTest, *svc.DiscordV2, *testClaim, time.Time) {
	t.Helper()
	h := newBrowserTest(t, false)
	if err := h.flow.Close(t.Context()); err != nil {
		t.Fatal("close unused in-memory QA flow")
	}
	base := time.Now().UTC().Truncate(time.Second)
	clockStart := time.Now()
	var samples atomic.Int32
	var nearExpiryNanos atomic.Int64
	clock := func() (time.Time, time.Time, time.Duration, bool) {
		n := samples.Add(1)
		elapsed := time.Duration(0)
		if n == 2 {
			nearExpiryNanos.Store(time.Since(clockStart).Nanoseconds())
			elapsed = 117 * time.Second
		} else if n > 2 {
			elapsed = 117*time.Second + time.Since(clockStart) - time.Duration(nearExpiryNanos.Load())
		}
		now := base.Add(elapsed)
		return now, now, elapsed, !(failCleanupSample && n == 3)
	}
	flow, err := svc.NewDiscordV2WithTime(h.cfg, repository, h.discord, h.transport, clock)
	if err != nil {
		t.Fatal("create durable DiscordV2 flow with injected qualified clock")
	}
	h.flow = flow
	h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x2a)}}
	h.handler = h.server.Handler()
	claim := h.create("56789ABCDEFG", "HJKMNPQRSTVW")
	return h, flow, claim, base
}

func waitDurableTerminal(t *testing.T, db *sql.DB, ctx context.Context, id string) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		var phase int
		if err := db.QueryRowContext(ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, id).Scan(&phase); err == nil && phase == int(svc.DiscordTerminal) {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("expiry timer did not commit the terminal claim before the deadline")
}

func waitCleanupSequence(t *testing.T, db *sql.DB, ctx context.Context) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		var called bool
		if err := db.QueryRowContext(ctx, `SELECT is_called FROM public.cleanup_audit_attempt_seq`).Scan(&called); err == nil && called {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("expiry cleanup did not reach the injected audit failure")
}

func waitDurableCleanupBlocked(t *testing.T, db *sql.DB, ctx context.Context) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		var blocked bool
		err := db.QueryRowContext(ctx, `SELECT EXISTS (SELECT 1 FROM pg_stat_activity WHERE pid<>pg_backend_pid() AND datname=current_database() AND state='active' AND wait_event_type='Lock' AND query LIKE '%v2_discord_claims%')`).Scan(&blocked)
		if err == nil && blocked {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("expiry timer did not attempt the no-op claim lookup before the deadline")
}

func waitDurableCleanupFinished(t *testing.T, db *sql.DB, ctx context.Context) {
	t.Helper()
	deadline := time.Now().Add(time.Second)
	for time.Now().Before(deadline) {
		var active bool
		err := db.QueryRowContext(ctx, `SELECT EXISTS (SELECT 1 FROM pg_stat_activity WHERE pid<>pg_backend_pid() AND datname=current_database() AND state='active' AND query LIKE '%v2_discord_claims%')`).Scan(&active)
		if err == nil && !active {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("observed no-op timer attempt did not finish before the deadline")
}

func randomQAPassword(t *testing.T) string {
	t.Helper()
	var raw [32]byte
	if _, err := rand.Read(raw[:]); err != nil {
		t.Fatal("generate disposable local PostgreSQL password")
	}
	return base64.RawURLEncoding.EncodeToString(raw[:])
}
