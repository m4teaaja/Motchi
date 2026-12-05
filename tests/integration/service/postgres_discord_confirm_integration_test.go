package service_test

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

const (
	durableConfirmStart = "23456789ABCD"
	durableConfirmCode  = "DEFGHJKMNPQR"
)

// durableConfirmCheckpoint wraps the disposable protected checkpoint. When armed,
// the next advance fails after the repository has already committed its SQL.
type durableConfirmCheckpoint struct {
	*svc.PostgresCheckpointStore
	armed atomic.Bool
	fired atomic.Bool
}

func (c *durableConfirmCheckpoint) AdvanceProtected(ctx context.Context, expected, next svc.ProtectedCheckpoint) error {
	if c.armed.Load() {
		c.fired.Store(true)
		return errors.New("injected protected checkpoint fault after SQL commit")
	}
	return c.PostgresCheckpointStore.AdvanceProtected(ctx, expected, next)
}

// durableConfirmFixture is a durable primary database and denial journal behind
// the browser flow. The checkpoint is wrapped so a test can fail its advance.
type durableConfirmFixture struct {
	t          *testing.T
	ctx        context.Context
	g          *v2GuardFixture
	h          *browserTest
	store      *svc.PostgresV2Store
	checkpoint *durableConfirmCheckpoint
}

func newDurableConfirmFixture(t *testing.T) *durableConfirmFixture {
	t.Helper()
	g := newV2GuardFixture(t)
	checkpoint := &durableConfirmCheckpoint{PostgresCheckpointStore: g.checkpoint}
	store, err := svc.NewPostgresV2Store(g.runtimeDB, checkpoint, g.journal)
	if err != nil || store.RequireInventoryPin(g.pin) != nil || store.Initialize(g.ctx) != nil || !store.Ready(g.ctx) {
		t.Fatal("durable repository did not reconcile behind the wrapped checkpoint")
	}
	h := newBrowserTest(t, false)
	if err := h.flow.Close(t.Context()); err != nil {
		t.Fatal("close unused in-memory QA flow")
	}
	flow, err := svc.NewDiscordV2(h.cfg, store.V2Repository(), h.discord, h.transport, func() (time.Time, time.Duration) {
		return time.Now().UTC(), 0
	})
	if err != nil {
		t.Fatal("create durable DiscordV2 browser flow")
	}
	h.flow = flow
	h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x2b)}}
	h.handler = h.server.Handler()
	return &durableConfirmFixture{t: t, ctx: g.ctx, g: g, h: h, store: store, checkpoint: checkpoint}
}

func (f *durableConfirmFixture) exec(statement string) {
	f.t.Helper()
	if _, err := f.g.primaryDB.ExecContext(f.ctx, statement); err != nil {
		f.t.Fatalf("exec %q: %v", statement, err)
	}
}

// confirmRows returns the primary discord.confirm rows with one outcome and reason.
func (f *durableConfirmFixture) confirmRows(label, outcome, reason string) []svc.AuditEvent {
	f.t.Helper()
	var rows []svc.AuditEvent
	for _, e := range f.g.primaryRows(label, "discord.confirm") {
		if e.Outcome == outcome && e.Reason == reason {
			rows = append(rows, e)
		}
	}
	return rows
}

func (f *durableConfirmFixture) phaseOf(id string) svc.DiscordPhase {
	f.t.Helper()
	var phase int
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT phase FROM public.v2_discord_claims WHERE claim_id=$1`, id).Scan(&phase); err != nil {
		f.t.Fatalf("read durable claim phase: %v", err)
	}
	return svc.DiscordPhase(phase)
}

func (f *durableConfirmFixture) requirePhase(label, id string, want svc.DiscordPhase) {
	f.t.Helper()
	if got := f.phaseOf(id); got != want {
		f.t.Fatalf("%s: durable phase %d, want %d", label, got, want)
	}
}

func (f *durableConfirmFixture) epochOf(id string) string {
	f.t.Helper()
	var epoch string
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT epoch FROM public.v2_discord_claims WHERE claim_id=$1`, id).Scan(&epoch); err != nil {
		f.t.Fatalf("read durable claim epoch: %v", err)
	}
	return epoch
}

// durableDecisionActor is the D pseudonym for the durable flow epoch.
func durableDecisionActor(epoch, account string) string {
	mac := hmac.New(sha256.New, []byte(epoch))
	_, _ = mac.Write([]byte("discord:" + account))
	return fmt.Sprintf("%x", mac.Sum(nil)[:16])
}

// seedAwaitingApproval moves a durable claim to AwaitingApproval for the verified
// account and returns its decision token. The verified-identity write belongs to
// package 3 and the durable store rejects it today, so this stands in for that
// write through the public UpdateDiscord transaction. A disposable denial keeps
// the seed write committed and is not one of the rows this package asserts.
func (f *durableConfirmFixture) seedAwaitingApproval(id string) [32]byte {
	f.t.Helper()
	var token [32]byte
	copy(token[:], bytes32(0x5d))
	seed := svc.DiscordAudit{At: time.Now().UTC().Truncate(time.Microsecond), Actor: strings.Repeat("c", 32),
		Subject: strings.Repeat("d", 32), Action: "qa.decision_seed", Outcome: "deny", Reason: "must_preserve"}
	err := f.store.UpdateDiscord(f.ctx, svc.DiscordSelector{ID: id}, func(claim *svc.DiscordClaim, tx svc.DiscordTransaction) error {
		if claim == nil {
			return svc.ErrUnavailable
		}
		claim.Phase = svc.DiscordAwaitingApproval
		claim.Identity = svc.DiscordIdentity{UserID: qaAccount, Username: "qa-durable-user"}
		claim.Decision = token
		return tx.Audit(seed)
	})
	if err != nil {
		f.t.Fatalf("seed awaiting approval through UpdateDiscord: %v", err)
	}
	return token
}

// restartStore reopens the same primary database, checkpoint and denial journal
// behind a new repository, as a process restart does. It requires reconciliation
// to succeed and admission to reopen.
func (f *durableConfirmFixture) restartStore(label string) {
	f.t.Helper()
	if err := f.g.journal.Close(); err != nil {
		f.t.Fatalf("%s: close journal before recovery: %v", label, err)
	}
	journal, err := svc.OpenDenialJournal(f.g.journalPath, 32, f.g.checkpoint)
	if err != nil {
		f.t.Fatalf("%s: reopen denial journal: %v", label, err)
	}
	f.g.journal = journal
	f.g.openJournals = append(f.g.openJournals, journal)
	store, err := svc.NewPostgresV2Store(f.g.runtimeDB, f.checkpoint, journal)
	if err != nil || store.RequireInventoryPin(f.g.pin) != nil || store.Initialize(f.ctx) != nil || !store.Ready(f.ctx) {
		f.t.Fatalf("%s: restart did not reconcile the repository", label)
	}
	f.store = store
}

// startedClaim creates a claim, binds its browser and stages the callback.
func (f *durableConfirmFixture) startedClaim(callbackCode string) *testClaim {
	f.t.Helper()
	c := f.h.create(durableConfirmStart, durableConfirmCode)
	f.h.bind(c, c.start, http.StatusSeeOther)
	f.h.callback(c, callbackCode, c.cookie)
	return c
}

// TestDurableDiscordConfirmCommitsOneAuditRowPerTransition: each successful browser
// confirmation commits exactly one row with the pinned tuple and pseudonyms, joined
// to the request ID of that request. Replays create no second success row.
func TestDurableDiscordConfirmCommitsOneAuditRowPerTransition(t *testing.T) {
	f := newDurableConfirmFixture(t)
	c := f.startedClaim("qa-oauth-code-durable-confirm")
	localID := claimSubjectHex(c.ID)

	local := f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
	f.h.check(local, http.StatusOK)
	rows := f.confirmRows("local confirmation", "allow", "confirmed")
	if len(rows) != 1 || rows[0].RequestID != local.Header().Get("X-Request-ID") || rows[0].Actor != localID || rows[0].Subject != localID {
		t.Fatalf("durable local confirmation rows = %+v, want one C->C row joined to request %q", rows, local.Header().Get("X-Request-ID"))
	}
	f.requirePhase("local confirmation", c.ID, svc.DiscordAvailable)

	replay := f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
	f.h.check(replay, http.StatusUnauthorized)
	if n := len(f.confirmRows("replayed local confirmation", "allow", "confirmed")); n != 1 {
		t.Fatalf("durable replay committed %d local success rows, want 1", n)
	}
	denials := f.confirmRows("replayed local confirmation", "deny", "wrong_phase")
	if len(denials) != 1 || denials[0].RequestID != replay.Header().Get("X-Request-ID") {
		t.Fatalf("durable replay denials = %+v, want one existing wrong_phase denial for request %q", denials, replay.Header().Get("X-Request-ID"))
	}
	f.requirePhase("replayed local confirmation", c.ID, svc.DiscordAvailable)

	f.seedAwaitingApproval(c.ID)
	c.token = f.h.view(c.cookie, qaAccount)
	epoch := f.epochOf(c.ID)
	approve := f.h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie)
	f.h.check(approve, http.StatusNoContent)
	if !strings.Contains(approve.Header().Get("Set-Cookie"), "Max-Age=0") {
		t.Fatal("durable approval did not clear the browser binding cookie")
	}
	approved := f.confirmRows("approval", "allow", "approved")
	if len(approved) != 1 || approved[0].RequestID != approve.Header().Get("X-Request-ID") || approved[0].Actor != durableDecisionActor(epoch, qaAccount) || approved[0].Subject != localID {
		t.Fatalf("durable approval rows = %+v, want one D->C row joined to request %q", approved, approve.Header().Get("X-Request-ID"))
	}
	f.requirePhase("approval", c.ID, svc.DiscordApproved)

	again := f.h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie)
	f.h.check(again, http.StatusUnauthorized)
	if n := len(f.confirmRows("replayed approval", "allow", "approved")); n != 1 {
		t.Fatalf("durable approval replay committed %d success rows, want 1", n)
	}
	f.requirePhase("replayed approval", c.ID, svc.DiscordApproved)
}

// TestDurableDiscordConfirmAuditFailureRollsBackPhase: when the audit row cannot
// commit, the phase change rolls back with it. The response is the generic 503
// not_ready, and a later retry still succeeds once the audit can commit.
func TestDurableDiscordConfirmAuditFailureRollsBackPhase(t *testing.T) {
	f := newDurableConfirmFixture(t)
	c := f.startedClaim("qa-oauth-code-durable-rollback")

	f.exec(`CREATE FUNCTION public.refuse_confirm_audit() RETURNS trigger LANGUAGE plpgsql AS $$BEGIN IF convert_from(NEW.event_body,'UTF8')::jsonb->>'Action'='discord.confirm' THEN RAISE EXCEPTION 'injected confirm audit failure'; END IF; RETURN NEW; END$$`)
	f.exec(`CREATE TRIGGER refuse_confirm_audit BEFORE INSERT ON public.v2_audit_events FOR EACH ROW EXECUTE FUNCTION public.refuse_confirm_audit()`)
	failed := f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
	f.exec(`DROP TRIGGER refuse_confirm_audit ON public.v2_audit_events`)
	f.exec(`DROP FUNCTION public.refuse_confirm_audit()`)
	f.h.requireNotReady(failed)
	f.requirePhase("refused local confirmation", c.ID, svc.DiscordStaged)
	if n := len(f.confirmRows("refused local confirmation", "allow", "confirmed")); n != 0 {
		t.Fatalf("refused local confirmation left %d committed success rows", n)
	}

	// A failed mandatory audit commit fences admission in the existing repository
	// (preserveDenialsLocked fails closed), so a retry in this process is refused
	// without success content. The rolled-back phase must survive a restart.
	if f.store.Ready(f.ctx) {
		t.Fatal("failed mandatory audit commit left durable admission open")
	}
	f.h.requireNotReady(f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie))
	f.restartStore("rolled-back local confirmation")
	f.requirePhase("restarted rolled-back local confirmation", c.ID, svc.DiscordStaged)
	if n := len(f.confirmRows("restarted rolled-back local confirmation", "allow", "confirmed")); n != 0 {
		t.Fatalf("restart found %d committed success rows for the rolled-back confirmation", n)
	}
}

// TestDurableDiscordConfirmCheckpointFaultSuppressesSuccess: a protected-checkpoint
// fault after the SQL commit suppresses success headers and keeps admission fenced.
// The committed phase and its audit row remain, and the response does not claim rollback.
func TestDurableDiscordConfirmCheckpointFaultSuppressesSuccess(t *testing.T) {
	t.Run("local code", func(t *testing.T) {
		f := newDurableConfirmFixture(t)
		c := f.startedClaim("qa-oauth-code-durable-checkpoint")
		f.checkpoint.armed.Store(true)
		failed := f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
		f.h.requireNotReady(failed)
		f.requirePhase("checkpoint fault after local confirmation", c.ID, svc.DiscordAvailable)
		rows := f.confirmRows("checkpoint fault after local confirmation", "allow", "confirmed")
		if len(rows) != 1 || rows[0].RequestID != failed.Header().Get("X-Request-ID") {
			t.Fatalf("checkpoint fault rows = %+v, want the committed row for request %q", rows, failed.Header().Get("X-Request-ID"))
		}
		if f.store.Ready(f.ctx) {
			t.Fatal("checkpoint fault left durable admission open")
		}
		f.h.requireNotReady(f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie))
	})

	t.Run("decision", func(t *testing.T) {
		f := newDurableConfirmFixture(t)
		c := f.startedClaim("qa-oauth-code-durable-decision-checkpoint")
		f.h.check(f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
		f.seedAwaitingApproval(c.ID)
		c.token = f.h.view(c.cookie, qaAccount)
		f.checkpoint.armed.Store(true)
		failed := f.h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie)
		f.h.requireNotReady(failed)
		f.requirePhase("checkpoint fault after approval", c.ID, svc.DiscordApproved)
		rows := f.confirmRows("checkpoint fault after approval", "allow", "approved")
		if len(rows) != 1 || rows[0].RequestID != failed.Header().Get("X-Request-ID") {
			t.Fatalf("checkpoint fault approval rows = %+v, want the committed row for request %q", rows, failed.Header().Get("X-Request-ID"))
		}
		if f.store.Ready(f.ctx) {
			t.Fatal("checkpoint fault after approval left durable admission open")
		}
		f.h.requireNotReady(f.h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie))
	})
}

// TestDurableDiscordConfirmOverlappingSubmissionsCommitOnce: overlapping copies
// of one local-code form produce one success row and one existing wrong-phase denial each.
func TestDurableDiscordConfirmOverlappingSubmissionsCommitOnce(t *testing.T) {
	f := newDurableConfirmFixture(t)
	c := f.startedClaim("qa-oauth-code-durable-overlap")
	const attempts = 4
	results := make(chan *httptest.ResponseRecorder, attempts)
	start := make(chan struct{})
	var wg sync.WaitGroup
	for range attempts {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			results <- f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie)
		}()
	}
	close(start)
	wg.Wait()
	close(results)
	ok, denied := 0, 0
	for w := range results {
		switch w.Code {
		case http.StatusOK:
			ok++
		case http.StatusUnauthorized:
			denied++
		default:
			t.Fatalf("durable overlapping confirmation returned status %d", w.Code)
		}
	}
	if ok != 1 || denied != attempts-1 {
		t.Fatalf("durable overlapping confirmations: %d succeeded and %d were denied, want 1 and %d", ok, denied, attempts-1)
	}
	if n := len(f.confirmRows("overlapping confirmations", "allow", "confirmed")); n != 1 {
		t.Fatalf("durable overlapping confirmations committed %d success rows, want 1", n)
	}
	if n := len(f.confirmRows("overlapping confirmations", "deny", "wrong_phase")); n != attempts-1 {
		t.Fatalf("durable overlapping confirmations kept %d wrong_phase denials, want %d", n, attempts-1)
	}
	f.requirePhase("overlapping confirmations", c.ID, svc.DiscordAvailable)
}
