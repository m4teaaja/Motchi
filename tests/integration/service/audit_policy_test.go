package service_test

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestV2AuditGoldenReplay(t *testing.T) {
	gold := loadBrowserGolden[struct {
		Audit []struct {
			Name, Action                       string
			Primary, Journal, Closed           bool
			Status, Mutations, Events, Spooled int
		}
	}](t, "policy")
	for _, v := range gold.Audit {
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			capacity := 8
			if !v.Journal {
				capacity = 0
			}
			journal := svc.NewMemoryDenialJournal(capacity)
			h.repo.denialJournal = journal
			h.repo.audit = svc.NewMemoryAudit(128, journal)
			var do func() int
			var mutations func() int
			switch v.Action {
			case "mutate", "deny":
				member := h.issueSession(false, "new")
				admin := h.issueSession(false, "admin")
				token := member.AccessToken
				if v.Action == "mutate" {
					token = admin.AccessToken
				}
				before := h.repo.v2[qaAccount].DeviceEpoch
				do = func() int { return h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, token).Code }
				mutations = func() int { return int(h.repo.v2[qaAccount].DeviceEpoch - before) }
			case "rotate":
				session := h.issueSession(true, "new")
				before := h.repo.v2[qaAccount].Refresh.Digest
				do = func() int {
					w := h.refresh(session.RefreshToken)
					checkV2Wire(t, w, 503, "refresh_not_committed", 602)
					return w.Code
				}
				mutations = func() int {
					if h.repo.v2[qaAccount].Refresh.Digest != before {
						return 1
					}
					return 0
				}
			case "activate":
				f := newReleaseFixture(t)
				inv, in := f.inventory(h, nil), f.input(1, "")
				do = func() int {
					if err := inv.Activate(t.Context(), []svc.ReleaseInput{in}); err != nil {
						return 503
					}
					return 204
				}
				mutations = func() int {
					if _, err := inv.Snapshot(t.Context()); err == nil {
						return 1
					}
					return 0
				}
			case "known-proof-failure", "pending-poll":
				c := h.create(qaStartCode, qaConfirmCode)
				do = func() int {
					return h.request("POST", qaPoll, jsonText(h.proof(c, nil, v.Action == "known-proof-failure")), "").Code
				}
			case "known-proof-replay":
				c := h.approved(nil)
				p := jsonText(h.proof(c, nil, false))
				h.check(h.request("POST", qaPoll, p, ""), 201)
				do = func() int { return h.request("POST", qaPoll, p, "").Code }
			case "known-callback-replay", "callback-denial", "unknown-callback":
				c := h.create(qaStartCode, qaConfirmCode)
				h.bind(c, c.start, 303)
				path := callbackTarget(c.State, "fixture-code", "")
				switch v.Action {
				case "known-callback-replay":
					h.check(h.request("GET", path, "", c.cookie), 303)
				case "callback-denial":
					path = callbackTarget(c.State, "", "access_denied")
				case "unknown-callback":
					path = callbackTarget(sha64("absent-state"), "fixture-code", "")
				}
				do = func() int { return h.request("GET", path, "", c.cookie).Code }
			case "invalidated-bearer":
				s := h.issueSession(false, "new")
				checkV2Wire(t, h.protected("DELETE", qaCurrent, "", s.AccessToken), 204, "", 0)
				do = func() int { return h.protected("GET", qaMe, "", s.AccessToken).Code }
			case "provider-denial":
				c := h.approved(nil)
				h.discord.members[qaAccount] = false
				do = func() int { return h.request("POST", qaPoll, jsonText(h.proof(c, nil, false)), "").Code }
			case "routine":
				queue := make(chan svc.RequestEvent, 1)
				queue <- svc.RequestEvent{}
				h.server.Config.Telemetry = queue
				do = func() int {
					w := h.request("GET", qaCallback, "", "")
					if h.server.TelemetryDrops() != 1 {
						t.Fatal("full telemetry did not increment the drop counter")
					}
					return w.Code
				}
			default:
				t.Fatalf("uncovered audit action %s", v.Action)
			}
			h.repo.audit.SetUnavailable(!v.Primary)
			before := len(h.repo.audit.Image().Records)
			status := do()
			after := h.repo.audit.Image().Records
			h.repo.audit.Flush()
			denials, err := journal.Entries()
			releaseMust(t, err)
			changed := 0
			if mutations != nil {
				changed = mutations()
			}
			if status != v.Status || len(after)-before != v.Events || len(denials) != v.Spooled ||
				h.repo.audit.AdmissionClosed() != v.Closed || changed != v.Mutations {
				t.Fatalf("status=%d events=%d journal=%d closed=%v changes=%d want %+v",
					status, len(after)-before, len(denials), h.repo.audit.AdmissionClosed(), changed, v)
			}
			if v.Closed && h.repo.audit.JournalFailures() != 1 {
				t.Fatal("missing operational signal")
			}
			if v.Action == "activate" && (after[before].Reason != "signed_promotion" || after[before].Release[2].Ordinal != 12) {
				t.Fatal("activation did not retain signed promotion provenance")
			}
		})
	}
}

type restoreJournal struct {
	*svc.MemoryDenialJournal
	override []svc.AuditEvent
}

func (j restoreJournal) Entries() ([]svc.AuditEvent, error) {
	return j.EntriesContext(context.Background())
}

func (j restoreJournal) EntriesContext(ctx context.Context) ([]svc.AuditEvent, error) {
	if err := ctx.Err(); err != nil {
		return nil, svc.ErrUnavailable
	}
	if j.override != nil {
		return j.override, nil
	}
	return j.MemoryDenialJournal.EntriesContext(ctx)
}

func auditFixture(at time.Time, outcome string) svc.DiscordAudit {
	return svc.DiscordAudit{At: at, Actor: strings.Repeat("a", 32), Subject: strings.Repeat("b", 32),
		RequestID: strings.Repeat("c", 32), Action: "admin.devices", Outcome: outcome, Reason: "fixture_decision"}
}

func TestV2AuditRestoreGoldenReplay(t *testing.T) {
	gold := loadBrowserGolden[struct {
		Restore []struct {
			Name, Change string
			Days         int
			Accepted     bool
		}
	}](t, "policy")
	for _, v := range gold.Restore {
		t.Run(v.Name, func(t *testing.T) {
			first, second := auditFixture(qaUTC, "allow"), auditFixture(qaUTC.Add(time.Second), "deny")
			journal := svc.NewMemoryDenialJournal(8)
			ledger := svc.NewMemoryAudit(16, journal)
			releaseMust(t, ledger.Commit(t.Context(), []svc.DiscordAudit{first}, func() {}, nil))
			prefix := ledger.Image().Head
			releaseMust(t, ledger.Commit(t.Context(), []svc.DiscordAudit{second}, func() {}, nil))
			checkpoint := ledger.Image().Checkpoint()
			checkpoint.Prefix = prefix
			err := ledger.Prune(qaUTC.Add(svc.AuditRetention), time.Duration(v.Days)*24*time.Hour, prefix)
			if v.Days < 90 {
				if err == nil || v.Accepted {
					t.Fatal("prune accepted less than 90 days")
				}
				return
			}
			if v.Days > 90 { // The longer retention policy delays the pruning date.
				if err == nil {
					t.Fatal("pruned an event younger than its configured retention")
				}
				err = ledger.Prune(qaUTC.Add(time.Duration(v.Days)*24*time.Hour), time.Duration(v.Days)*24*time.Hour, prefix)
			}
			releaseMust(t, err)
			candidate := ledger.Image()
			restoring := restoreJournal{MemoryDenialJournal: journal}
			switch v.Change {
			case "record":
				candidate.Records[0].Outcome = "allow"
			case "checkpoint":
				candidate.Prefix.Digest[0] ^= 1
			case "missing":
				candidate.Prefix = svc.AuditAnchor{}
			case "duplicate", "conflicting-duplicate":
				e := candidate.Records[0].AuditEvent
				restoring.override = []svc.AuditEvent{e, e}
				if v.Change == "conflicting-duplicate" {
					restoring.override[1].Reason = "other"
				}
			case "forged-chain":
				forged := svc.NewMemoryAudit(16, journal)
				first.Outcome = "deny"
				releaseMust(t, forged.Commit(t.Context(), []svc.DiscordAudit{first}, func() {}, nil))
				alternate := forged.Image().Head
				releaseMust(t, forged.Commit(t.Context(), []svc.DiscordAudit{second}, func() {}, nil))
				releaseMust(t, forged.Prune(qaUTC.Add(svc.AuditRetention), svc.AuditRetention, alternate))
				candidate = forged.Image()
				releaseMust(t, svc.NewMemoryAudit(16, journal).Restore(candidate, candidate.Checkpoint()))
			case "":
			default:
				t.Fatalf("uncovered restore change %s", v.Change)
			}
			restored := svc.NewMemoryAudit(16, restoring)
			err = restored.Restore(candidate, checkpoint)
			if (err == nil) != v.Accepted || restored.AdmissionClosed() == v.Accepted {
				t.Fatalf("restore accepted=%v, admission closed=%v, want accepted=%v", err == nil, restored.AdmissionClosed(), v.Accepted)
			}
			if v.Accepted && len(restored.Image().Records) != 1 {
				t.Fatal("restore duplicated an exact journal event")
			}
		})
	}
}

func TestRoutineTelemetryCompletesWhileAuditCommitStalled(t *testing.T) {
	h := newAuthTest(t)
	sink := make(chan svc.RequestEvent, 1)
	sink <- svc.RequestEvent{}
	h.server.Config.Telemetry = sink
	h.server.Config.BearerMissIngress = svc.NewAdmission(svc.AdmissionConfig{PerSource: 1, Shared: 10}, &clock{now: qaUTC})
	c := h.create(qaStartCode, qaConfirmCode)
	initialDrops := h.server.TelemetryDrops()
	pending := jsonText(h.proof(c, nil, false))
	entered, release, done := make(chan struct{}), make(chan struct{}), make(chan error, 1)
	defer func() {
		close(release)
		if err := <-done; err != nil {
			t.Error(err)
		}
	}()
	go func() {
		done <- h.repo.audit.Commit(context.Background(), []svc.DiscordAudit{auditFixture(qaUTC, "allow")}, func() { close(entered); <-release }, nil)
	}()
	select {
	case <-entered:
	case <-time.After(2 * time.Second):
		t.Fatal("mandatory transaction did not start")
	}
	requests := []struct {
		method, path, body string
		miss               bool
		want               int
	}{
		{"GET", qaMe, "", false, 401},
		{"GET", qaMe, "", true, 401},
		{"GET", qaMe, "", true, 429},
		{"GET", callbackTarget(sha64("unknown"), "fixture-code", ""), "", false, 303},
		{"POST", qaPoll, pending, false, 202},
	}
	finished := make(chan []int, 1)
	// Build requests in the test goroutine. The worker uses public HTTP only.
	handler := h.server.QAHandler()
	var work []*http.Request
	for _, r := range requests {
		req, _ := h.req(r.method, r.path, r.body, "", nil)
		if r.miss {
			req.Header.Set("Authorization", "Bearer invalid")
			req.RemoteAddr = "192.0.2.1:1234"
		}
		work = append(work, req)
	}
	go func() {
		status := make([]int, 0, len(work))
		for _, req := range work {
			w := httptest.NewRecorder()
			handler.ServeHTTP(w, req)
			status = append(status, w.Code)
		}
		finished <- status
	}()
	select {
	case status := <-finished:
		for n, code := range status {
			if code != requests[n].want {
				t.Fatalf("request %s: got %d, want %d", requests[n].path, code, requests[n].want)
			}
		}
	case <-time.After(2 * time.Second):
		t.Fatal("routine traffic waited for the mandatory audit transaction")
	}
	if h.server.TelemetryDrops()-initialDrops != uint64(len(requests)) {
		t.Fatal("telemetry drop count differs")
	}
}

func TestV2AuditReconcilesBeforeContinuingMandatoryCommit(t *testing.T) {
	journal := svc.NewMemoryDenialJournal(2)
	audit := svc.NewMemoryAudit(16, journal)
	initial := audit.Image()
	audit.SetUnavailable(true)
	deny := auditFixture(qaUTC, "deny")
	allow := auditFixture(qaUTC, "allow")
	mutate := func() { t.Fatal("state changed during audit outage or unreconciled recovery") }
	if !errors.Is(audit.Commit(t.Context(), []svc.DiscordAudit{deny}, mutate, nil), svc.ErrUnavailable) {
		t.Fatal("outage did not reject the mandatory transaction")
	}
	audit.SetUnavailable(false)
	if !errors.Is(audit.Commit(t.Context(), []svc.DiscordAudit{allow}, mutate, nil), svc.ErrUnavailable) {
		t.Fatal("mutation proceeded before journal reconciliation")
	}
	releaseMust(t, audit.Restore(initial, initial.Checkpoint()))
	image := audit.Image()
	if len(image.Records) != 1 || image.Records[0].DiscordAudit != deny {
		t.Fatal("restored ledger lost the independently stored denial")
	}
	releaseMust(t, audit.Restore(image, image.Checkpoint()))
	releaseMust(t, audit.RetireJournal(image.Checkpoint()))
	committed := false
	releaseMust(t, audit.Commit(t.Context(), []svc.DiscordAudit{allow}, func() { committed = true }, nil))
	if !committed || audit.Image().LastEventID != 2 {
		t.Fatal("reconciled audit did not advance atomically")
	}
}

func TestAuditRestoreRejectsJournalReplayOfRetiredID(t *testing.T) {
	empty := svc.NewMemoryDenialJournal(8)
	ledger := svc.NewMemoryAudit(16, empty)
	event := auditFixture(qaUTC, "deny")
	releaseMust(t, ledger.Commit(t.Context(), []svc.DiscordAudit{event}, func() {}, nil))
	prefix := ledger.Image().Head
	releaseMust(t, ledger.Prune(qaUTC.Add(svc.AuditRetention), svc.AuditRetention, prefix))
	image := ledger.Image()
	replayed := restoreJournal{MemoryDenialJournal: empty, override: []svc.AuditEvent{{ID: prefix.EventID, DiscordAudit: event}}}
	restored := svc.NewMemoryAudit(16, replayed)
	if err := restored.Restore(image, image.Checkpoint()); err == nil || !restored.AdmissionClosed() {
		t.Fatal("restore readmitted an event whose ID belongs to the pruned prefix")
	}
}

// stalledJournal blocks inside Append to model a journal sync that never
// returns, so unrelated work must not wait on it.
type stalledJournal struct {
	svc.DenialJournal
	entered chan struct{}
	release chan struct{}
	once    sync.Once
}

func (j *stalledJournal) Append(e svc.AuditEvent) error {
	j.once.Do(func() { close(j.entered) })
	<-j.release
	return j.DenialJournal.Append(e)
}

func TestUnrelatedAuthAndReadinessProceedDuringJournalStall(t *testing.T) {
	h := newAuthTest(t)
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	h.repo.audit = svc.NewMemoryAudit(128, stalled)
	h.repo.denialJournal = stalled
	done := make(chan error, 1)
	go func() { done <- h.repo.audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}) }()
	select {
	case <-stalled.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("denial journal sync did not begin")
	}
	// Readiness is served from a separate lane and must not wait on the journal.
	rw := httptest.NewRecorder()
	h.server.InternalHandler().ServeHTTP(rw, httptest.NewRequest("GET", "/readyz", nil))
	expectStatus(t, rw, 200)
	// Unrelated auth (a fresh challenge) proceeds while the journal sync stalls.
	w := h.request("POST", qaChallenge, jsonText(map[string]string{"operation": "refresh", "devicePublicKey": sha64("unrelated-auth")}), "")
	checkV2Wire(t, w, 201, "", 0)
	close(stalled.release)
	releaseMust(t, <-done)
}

func TestAuditReadsProceedDuringJournalStall(t *testing.T) {
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, stalled)
	audit.SetUnavailable(true)
	done := make(chan error, 1)
	go func() { done <- audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}) }()
	select {
	case <-stalled.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("denial journal sync did not begin")
	}
	// Journal I/O has a single bounded owner: the audit lock is not held across
	// the append, so image reads and admission checks proceed immediately.
	_ = audit.Image()
	if audit.AdmissionClosed() {
		t.Fatal("admission closed by an unrelated journal sync")
	}
	close(stalled.release)
	releaseMust(t, <-done)
}

func TestRepoLockCtxCancellation(t *testing.T) {
	r := newRepo(&clock{now: qaUTC})
	r.mu.Lock()
	defer r.mu.Unlock()
	ctx, cancel := context.WithCancel(context.Background())
	acquired := make(chan bool, 1)
	go func() { acquired <- r.mu.LockCtx(ctx) }()
	cancel()
	select {
	case ok := <-acquired:
		if ok {
			t.Fatal("LockCtx acquired after cancellation")
		}
	case <-time.After(2 * time.Second):
		t.Fatal("LockCtx did not observe cancellation")
	}
}

// TestRestoreBarrierWaitsForInflightDenial verifies Restore cannot reopen
// admission while a reserved denial is still in flight to the journal: it waits
// on the ordered writer's drain before reading the journal.
func TestRestoreBarrierWaitsForInflightDenial(t *testing.T) {
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, stalled)
	initial := audit.Image()
	audit.SetUnavailable(true)
	deny := auditFixture(qaUTC, "deny")
	preserved := make(chan error, 1)
	go func() { preserved <- audit.PreserveDenials([]svc.DiscordAudit{deny}) }()
	select {
	case <-stalled.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("denial journal sync did not begin")
	}
	audit.SetUnavailable(false)
	restored := make(chan error, 1)
	go func() { restored <- audit.Restore(initial, initial.Checkpoint()) }()
	select {
	case err := <-restored:
		t.Fatalf("restore reopened before the in-flight denial landed: %v", err)
	case <-time.After(50 * time.Millisecond):
	}
	close(stalled.release)
	releaseMust(t, <-preserved)
	releaseMust(t, <-restored)
	if image := audit.Image(); len(image.Records) != 1 || image.Records[0].DiscordAudit != deny {
		t.Fatal("restored ledger lost the in-flight denial")
	}
}

type postFlushEntriesGate struct {
	svc.DenialJournal
	armed   atomic.Bool
	entered chan struct{}
	release chan struct{}
}

func (j *postFlushEntriesGate) Entries() ([]svc.AuditEvent, error) {
	return j.EntriesContext(context.Background())
}

func (j *postFlushEntriesGate) EntriesContext(ctx context.Context) ([]svc.AuditEvent, error) {
	if j.armed.CompareAndSwap(true, false) {
		close(j.entered)
		select {
		case <-j.release:
		case <-ctx.Done():
			return nil, svc.ErrUnavailable
		}
	}
	return j.DenialJournal.EntriesContext(ctx)
}

func TestRestoreIncludesDenialReservedAfterFlushBeforeJournalRead(t *testing.T) {
	journal := &postFlushEntriesGate{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, journal)
	initial := audit.Image()
	journal.armed.Store(true)
	restored := make(chan error, 1)
	go func() { restored <- audit.RestoreContext(t.Context(), initial, initial.Checkpoint()) }()
	select {
	case <-journal.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("restore did not reach journal read after writer flush")
	}
	denial := auditFixture(qaUTC, "deny")
	preserved := make(chan error, 1)
	go func() { preserved <- audit.PreserveDenialsContext(t.Context(), []svc.DiscordAudit{denial}) }()
	select {
	case err := <-preserved:
		releaseMust(t, err)
	case <-time.After(2 * time.Second):
		t.Fatal("post-flush denial was not acknowledged")
	}
	close(journal.release)
	select {
	case err := <-restored:
		releaseMust(t, err)
	case <-time.After(2 * time.Second):
		t.Fatal("restore did not reconcile post-flush denial")
	}
	image := audit.Image()
	if len(image.Records) != 1 || image.Records[0].DiscordAudit != denial {
		t.Fatal("restore reopened with a post-flush denial missing")
	}
}

func TestDenialQueueOverflowFailsClosedAndCannotRestoreClearFence(t *testing.T) {
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(128), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(256, stalled)
	initial := audit.Image()
	audit.SetUnavailable(true)
	deny := auditFixture(qaUTC, "deny")
	results := make(chan error, 66)
	go func() { results <- audit.PreserveDenials([]svc.DiscordAudit{deny}) }()
	select {
	case <-stalled.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("journal writer did not reach the injected stall")
	}
	var wg sync.WaitGroup
	for i := 0; i < 65; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			results <- audit.PreserveDenials([]svc.DiscordAudit{deny})
		}()
	}
	select {
	case <-time.After(2 * time.Second):
		t.Fatal("full denial queue did not return overflow")
	case <-func() chan struct{} {
		ready := make(chan struct{})
		go func() {
			for !audit.AdmissionClosed() {
				time.Sleep(time.Millisecond)
			}
			close(ready)
		}()
		return ready
	}():
	}
	if !audit.AdmissionClosed() {
		t.Fatal("queue overflow failed to close admission")
	}
	close(stalled.release)
	wg.Wait()
	close(results)
	errorsSeen := 0
	for err := range results {
		if errors.Is(err, svc.ErrUnavailable) {
			errorsSeen++
		}
	}
	if errorsSeen != 1 {
		t.Fatalf("queue overflow callers received %d unavailable results, want 1", errorsSeen)
	}
	_ = audit.FlushContext(t.Context())
	audit.SetUnavailable(false)
	if err := audit.Restore(initial, initial.Checkpoint()); err == nil || !audit.AdmissionClosed() {
		t.Fatalf("restore cleared overflow fence: err=%v closed=%v", err, audit.AdmissionClosed())
	}
}

func TestRestoreContextCancellationDoesNotHoldAuditMutex(t *testing.T) {
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, stalled)
	initial := audit.Image()
	audit.SetUnavailable(true)
	preserved := make(chan error, 1)
	go func() { preserved <- audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}) }()
	select {
	case <-stalled.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("journal writer did not reach the injected stall")
	}
	audit.SetUnavailable(false)
	ctx := &observedDoneContext{done: make(chan struct{}), doneCalls: make(chan struct{}, 4)}
	cancel := func() { close(ctx.done) }
	done := make(chan error, 1)
	go func() { done <- audit.RestoreContext(ctx, initial, initial.Checkpoint()) }()
	for i := 0; i < 2; i++ {
		select {
		case <-ctx.doneCalls:
		case <-time.After(time.Second):
			t.Fatal("restore did not reach its writer acknowledgement barrier")
		}
	}
	select {
	case err := <-done:
		t.Fatalf("restore returned before the stalled writer was released: %v", err)
	case <-time.After(20 * time.Millisecond):
	}
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, svc.ErrUnavailable) {
			t.Fatalf("cancelled restore error=%v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("restore did not observe cancellation while journal sync was stalled")
	}
	readDone := make(chan struct{})
	go func() { _ = audit.Image(); close(readDone) }()
	select {
	case <-readDone:
	case <-time.After(time.Second):
		t.Fatal("cancelled restore retained the audit mutex")
	}
	close(stalled.release)
	releaseMust(t, <-preserved)
	audit.Flush()
}

type observedDoneContext struct {
	done      chan struct{}
	doneCalls chan struct{}
}

func (c *observedDoneContext) Done() <-chan struct{} {
	select {
	case c.doneCalls <- struct{}{}:
	default:
	}
	return c.done
}

func (c *observedDoneContext) Deadline() (time.Time, bool) { return time.Time{}, false }
func (c *observedDoneContext) Err() error {
	select {
	case <-c.done:
		return context.Canceled
	default:
		return nil
	}
}
func (c *observedDoneContext) Value(any) any { return nil }

type failingDenialJournal struct{}

func (failingDenialJournal) Append(svc.AuditEvent) error        { return svc.ErrUnavailable }
func (failingDenialJournal) Entries() ([]svc.AuditEvent, error) { return nil, nil }
func (failingDenialJournal) EntriesContext(ctx context.Context) ([]svc.AuditEvent, error) {
	if err := ctx.Err(); err != nil {
		return nil, svc.ErrUnavailable
	}
	return nil, nil
}
func (failingDenialJournal) RetireContext(ctx context.Context, _ []svc.AuditEvent) error {
	if err := ctx.Err(); err != nil {
		return svc.ErrUnavailable
	}
	return svc.ErrUnavailable
}

func TestDenialAppendFailurePropagatesToCaller(t *testing.T) {
	audit := svc.NewMemoryAudit(8, failingDenialJournal{})
	audit.SetUnavailable(true)
	err := audit.PreserveDenialsContext(t.Context(), []svc.DiscordAudit{auditFixture(qaUTC, "deny")})
	if !errors.Is(err, svc.ErrUnavailable) || !audit.AdmissionClosed() || audit.JournalFailures() != 1 {
		t.Fatalf("append failure err=%v closed=%v failures=%d", err, audit.AdmissionClosed(), audit.JournalFailures())
	}
}

func TestFailedMandatoryCommitWaitsAfterSerializationRelease(t *testing.T) {
	stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(8), entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, stalled)
	audit.SetUnavailable(true)
	serializationReleased := make(chan struct{})
	done := make(chan error, 1)
	go func() {
		done <- audit.Commit(context.Background(), []svc.DiscordAudit{auditFixture(qaUTC, "deny")}, func() { t.Error("failed commit published state") }, func() { close(serializationReleased) })
	}()
	select {
	case <-serializationReleased:
	case <-time.After(time.Second):
		t.Fatal("repository serialization was not released before awaiting journal I/O")
	}
	select {
	case <-stalled.entered:
	case <-time.After(time.Second):
		t.Fatal("mandatory denial did not reach the single journal writer")
	}
	select {
	case err := <-done:
		t.Fatalf("failed commit returned before denial durability acknowledgement: %v", err)
	case <-time.After(20 * time.Millisecond):
	}
	close(stalled.release)
	if err := <-done; !errors.Is(err, svc.ErrUnavailable) {
		t.Fatalf("failed mandatory transaction error=%v", err)
	}
	entries, err := stalled.DenialJournal.Entries()
	if err != nil || len(entries) != 1 || entries[0].Outcome != "deny" {
		t.Fatalf("mandatory denial was not durable before return: entries=%v err=%v", entries, err)
	}
}

func TestDuplicatePollAndRefreshUseBoundedLaneAcrossStalledAudit(t *testing.T) {
	for _, route := range []string{"poll", "refresh"} {
		t.Run(route, func(t *testing.T) {
			h := newAuthTest(t)
			var path, body string
			switch route {
			case "poll":
				c := h.approved(nil)
				path, body = qaPoll, jsonText(h.proof(c, nil, false))
			case "refresh":
				session := h.issueSession(true, "new")
				path, body = qaRefresh, h.refreshBody(session.RefreshToken, qaDeviceKey(false))
			}
			stalled := &stalledJournal{DenialJournal: svc.NewMemoryDenialJournal(64), entered: make(chan struct{}), release: make(chan struct{})}
			h.repo.audit = svc.NewMemoryAudit(128, stalled)
			h.repo.denialJournal = stalled
			// A failed poll reservation runs no membership work, so the poll route
			// keeps the audit available until the first poll is inside membership.
			// The refresh route keeps the outage from the start.
			if route == "refresh" {
				h.repo.audit.SetUnavailable(true)
			}
			providerEntered, providerRelease := make(chan struct{}), make(chan struct{})
			h.discord.check = func(ctx context.Context, _ string) error {
				select {
				case <-providerEntered:
				default:
					close(providerEntered)
				}
				select {
				case <-providerRelease:
					return nil
				case <-ctx.Done():
					return svc.ErrUnavailable
				}
			}
			firstReq, firstResp := h.req(http.MethodPost, path, body, "", nil)
			firstDone := make(chan struct{})
			go func() { h.server.QAHandler().ServeHTTP(firstResp, firstReq); close(firstDone) }()
			select {
			case <-providerEntered:
			case <-time.After(2 * time.Second):
				t.Fatal("first exchange did not reach provider barrier")
			}
			if route == "poll" {
				// The first poll already committed its issuing reservation, so the
				// duplicates now meet the outage on their replay audit.
				h.repo.audit.SetUnavailable(true)
			}
			updates := make(chan struct{}, 7)
			h.repo.updateDiscordHook = func() { updates <- struct{}{} }
			requests := make([]*http.Request, 7)
			responses := make([]*httptest.ResponseRecorder, 7)
			cancels := make([]context.CancelFunc, 7)
			dones := make([]chan struct{}, 7)
			for i := range requests {
				ctx, cancel := context.WithCancel(context.Background())
				cancels[i] = cancel
				requests[i], responses[i] = h.req(http.MethodPost, path, body, "", nil)
				requests[i] = requests[i].WithContext(ctx)
				dones[i] = make(chan struct{})
				go func(req *http.Request, resp *httptest.ResponseRecorder, done chan struct{}) {
					h.server.QAHandler().ServeHTTP(resp, req)
					close(done)
				}(requests[i], responses[i], dones[i])
			}
			for i := 0; i < len(requests); i++ {
				select {
				case <-updates:
				case <-time.After(2 * time.Second):
					t.Fatalf("duplicate %d did not reach the replay audit inside the bounded lane", i+1)
				}
			}
			select {
			case <-stalled.entered:
			case <-time.After(2 * time.Second):
				t.Fatal("replay denial did not reach the stalled journal")
			}
			unrelatedReq, unrelatedResp := h.req("POST", qaChallenge, jsonText(map[string]string{"operation": "refresh", "devicePublicKey": sha64("unrelated-after-replay-cancel")}), "", nil)
			unrelatedDone := make(chan struct{})
			go func() { h.server.QAHandler().ServeHTTP(unrelatedResp, unrelatedReq); close(unrelatedDone) }()
			select {
			case <-unrelatedDone:
				t.Fatalf("unrelated issuance bypassed the saturated replay lane: status=%d", unrelatedResp.Code)
			case <-time.After(20 * time.Millisecond):
			}
			cancels[0]()
			select {
			case <-dones[0]:
			case <-time.After(time.Second):
				t.Fatal("cancelled replay did not release its bounded permit")
			}
			select {
			case <-unrelatedDone:
			case <-time.After(time.Second):
				t.Fatal("unrelated issuance did not proceed after replay cancellation released a permit")
			}
			checkV2Wire(t, unrelatedResp, 201, "", 0)
			for i := 1; i < len(cancels); i++ {
				cancels[i]()
			}
			close(stalled.release)
			close(providerRelease)
			select {
			case <-firstDone:
			case <-time.After(2 * time.Second):
				t.Fatal("first exchange did not leave its provider barrier")
			}
			for i := 1; i < len(dones); i++ {
				select {
				case <-dones[i]:
				case <-time.After(2 * time.Second):
					t.Fatalf("cancelled replay %d retained its permit", i+1)
				}
			}
		})
	}
}

// TestOrderedDenialWriterPreservesIDOrder verifies concurrent denial
// reservations reach the journal in monotonic ID order through the single
// ordered writer, so a strict journal never fences on an out-of-order append.
func TestOrderedDenialWriterPreservesIDOrder(t *testing.T) {
	journal := &strictOrderJournal{journal: svc.NewMemoryDenialJournal(128)}
	audit := svc.NewMemoryAudit(128, journal)
	audit.SetUnavailable(true)
	firstAppend := make(chan struct{})
	releaseFirst := make(chan struct{})
	journal.firstAppend = firstAppend
	journal.releaseFirst = releaseFirst
	firstDone := make(chan error, 1)
	go func() { firstDone <- audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}) }()
	select {
	case <-firstAppend:
	case <-time.After(time.Second):
		t.Fatal("first denial did not reach the ordered writer")
	}
	// Reserve every later ID while ID 1 is stopped inside Append. Waiting for
	// each reservation before starting the next makes the expected journal
	// order independent of goroutine scheduling.
	queued := make([]chan error, 63)
	for i := range queued {
		queued[i] = make(chan error, 1)
		go func(done chan error) {
			done <- audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")})
		}(queued[i])
		wantID := uint64(i + 2)
		deadline := time.Now().Add(time.Second)
		for audit.Image().LastEventID < wantID && time.Now().Before(deadline) {
			time.Sleep(time.Millisecond)
		}
		if got := audit.Image().LastEventID; got != wantID {
			t.Fatalf("reservation %d was not observed in order: last ID=%d", wantID, got)
		}
	}
	close(releaseFirst)
	if err := <-firstDone; err != nil {
		t.Fatal(err)
	}
	for i, done := range queued {
		if err := <-done; err != nil {
			t.Fatalf("queued denial %d failed: %v", i+2, err)
		}
	}
	audit.Flush()
	if audit.AdmissionClosed() {
		t.Fatal("ordered writer fenced on an out-of-order append")
	}
	entries, err := journal.Entries()
	releaseMust(t, err)
	if len(entries) != 64 {
		t.Fatalf("expected 64 ordered denials, got %d", len(entries))
	}
}

// strictOrderJournal rejects an append whose ID does not exceed the previous
// one, so an out-of-order reservation reaching the journal is observable.
type strictOrderJournal struct {
	journal      *svc.MemoryDenialJournal
	mu           sync.Mutex
	last         uint64
	firstAppend  chan struct{}
	releaseFirst chan struct{}
}

type stalledRetireJournal struct {
	svc.DenialJournal
	entered chan struct{}
	release chan struct{}
}

func (j *stalledRetireJournal) Retire(events []svc.AuditEvent) error {
	return j.RetireContext(context.Background(), events)
}

func (j *stalledRetireJournal) RetireContext(ctx context.Context, events []svc.AuditEvent) error {
	close(j.entered)
	select {
	case <-j.release:
	case <-ctx.Done():
		return svc.ErrUnavailable
	}
	return j.DenialJournal.RetireContext(ctx, events)
}

func TestRetireCheckpointIODoesNotHoldAuditMutex(t *testing.T) {
	base := svc.NewMemoryDenialJournal(8)
	journal := &stalledRetireJournal{DenialJournal: base, entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, journal)
	initial := audit.Image()
	audit.SetUnavailable(true)
	if err := audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}); err != nil {
		t.Fatal(err)
	}
	audit.SetUnavailable(false)
	if err := audit.Restore(initial, initial.Checkpoint()); err != nil {
		t.Fatal(err)
	}
	image := audit.Image()
	done := make(chan error, 1)
	go func() { done <- audit.RetireJournal(image.Checkpoint()) }()
	select {
	case <-journal.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("retirement did not reach the injected checkpoint stall")
	}
	read := make(chan struct{})
	go func() { _ = audit.Image(); close(read) }()
	select {
	case <-read:
	case <-time.After(time.Second):
		t.Fatal("retirement held the audit mutex during journal I/O")
	}
	close(journal.release)
	releaseMust(t, <-done)
}

type stalledEntriesJournal struct {
	svc.DenialJournal
	entered chan struct{}
	release chan struct{}
	stall   bool
}

func (j *stalledEntriesJournal) Entries() ([]svc.AuditEvent, error) {
	return j.EntriesContext(context.Background())
}

func (j *stalledEntriesJournal) EntriesContext(ctx context.Context) ([]svc.AuditEvent, error) {
	if j.stall {
		close(j.entered)
		select {
		case <-j.release:
		case <-ctx.Done():
			return nil, svc.ErrUnavailable
		}
	}
	return j.DenialJournal.EntriesContext(ctx)
}

func TestRestoreJournalReadDoesNotHoldAuditMutex(t *testing.T) {
	base := svc.NewMemoryDenialJournal(8)
	journal := &stalledEntriesJournal{DenialJournal: base, entered: make(chan struct{}), release: make(chan struct{})}
	audit := svc.NewMemoryAudit(16, journal)
	initial := audit.Image()
	audit.SetUnavailable(true)
	if err := audit.PreserveDenials([]svc.DiscordAudit{auditFixture(qaUTC, "deny")}); err != nil {
		t.Fatal(err)
	}
	audit.SetUnavailable(false)
	journal.stall = true
	done := make(chan error, 1)
	go func() { done <- audit.Restore(initial, initial.Checkpoint()) }()
	select {
	case <-journal.entered:
	case <-time.After(2 * time.Second):
		t.Fatal("restore did not reach the injected journal read stall")
	}
	read := make(chan struct{})
	go func() { _ = audit.Image(); close(read) }()
	select {
	case <-read:
	case <-time.After(time.Second):
		t.Fatal("restore held the audit mutex during journal read")
	}
	close(journal.release)
	releaseMust(t, <-done)
}

func (j *strictOrderJournal) Append(e svc.AuditEvent) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	if e.ID <= j.last {
		return svc.ErrUnavailable
	}
	if e.ID == 1 && j.firstAppend != nil {
		close(j.firstAppend)
		<-j.releaseFirst
	}
	j.last = e.ID
	return j.journal.Append(e)
}
func (j *strictOrderJournal) Entries() ([]svc.AuditEvent, error) {
	return j.journal.Entries()
}
func (j *strictOrderJournal) EntriesContext(ctx context.Context) ([]svc.AuditEvent, error) {
	return j.journal.EntriesContext(ctx)
}
func (j *strictOrderJournal) RetireContext(ctx context.Context, entries []svc.AuditEvent) error {
	return j.journal.RetireContext(ctx, entries)
}
