package service_test

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"net/http"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// durablePollFixture is the durable browser fixture with a provider probe. The
// probe runs at the start of every token redemption, before the provider stub
// answers, so a test can observe the durable claim at the moment of provider work.
type durablePollFixture struct {
	*durableConfirmFixture
	probe func()
}

func newDurablePollFixture(t *testing.T) *durablePollFixture {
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
	fx := &durablePollFixture{durableConfirmFixture: &durableConfirmFixture{t: t, ctx: g.ctx, g: g, h: h, store: store, checkpoint: checkpoint}}
	inner := h.transport
	h.transport = tokenTransport(func(r *http.Request) (*http.Response, error) {
		if r.URL.Path == qaTokenPath && fx.probe != nil {
			fx.probe()
		}
		return inner.RoundTrip(r)
	})
	fx.rewire()
	return fx
}

func durableRememberedSession(f *durablePollFixture) svc.AuthResult {
	f.t.Helper()
	remember := true
	claim := f.h.approved(&remember)
	w := f.h.request("POST", qaPoll, jsonText(f.h.proof(claim, &remember, false)), "")
	f.h.check(w, http.StatusCreated)
	return dto[svc.AuthResult](f.t, w)
}

func durableRefreshRequest(f *durablePollFixture, token string, key ed25519.PrivateKey) (testClaim, string) {
	f.t.Helper()
	w := f.h.request("POST", qaChallenge, jsonText(map[string]string{"operation": "refresh", "devicePublicKey": b64(key.Public().(ed25519.PublicKey))}), "")
	f.h.check(w, http.StatusCreated)
	challenge := dto[testClaim](f.t, w)
	digest := sha256.Sum256(decodedBrowser(f.t, token))
	proof := proofGolden{Issuer: f.h.cfg.ProofIssuer, Audience: f.h.cfg.ProofAudience, Operation: "refresh",
		ID: challenge.ID, Nonce: challenge.Nonce, State: challenge.State, Expiry: challenge.Expiry,
		Context: b64(digest[:]), Ed25519Public: b64(key.Public().(ed25519.PublicKey))}
	proof.Signature = b64(ed25519.Sign(key, proofMessage(f.t, proof)))
	return challenge, refreshWire(proof, token)
}

// rewire builds a new flow, server and handler over the fixture's current store.
// A test calls it after restartStore so that later requests reach the reopened
// repository, not the fenced one the earlier handler was built over.
func (f *durablePollFixture) rewire() {
	f.t.Helper()
	h := f.h
	flow, err := svc.NewDiscordV2(h.cfg, f.store.V2Repository(), h.discord, h.transport, h.clock.now)
	if err != nil {
		f.t.Fatal("create durable DiscordV2 poll flow")
	}
	h.flow = flow
	h.server = &svc.Server{DiscordV2: flow, Config: svc.ServerConfig{ListenerMode: svc.PublicListenerV2, V2BindingKey: bytes32(0x2b)}}
	h.handler = h.server.Handler()
}

// rowCount counts every committed durable audit row.
func (f *durablePollFixture) rowCount() int {
	f.t.Helper()
	var n int
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_audit_events`).Scan(&n); err != nil {
		f.t.Fatalf("count durable audit rows: %v", err)
	}
	return n
}

func (f *durablePollFixture) acceptedFloors(label string) (time.Time, time.Time) {
	f.t.Helper()
	var primary time.Time
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&primary); err != nil {
		f.t.Fatalf("%s: read primary accepted-time floor: %v", label, err)
	}
	protected, err := f.checkpoint.LoadProtected(f.ctx)
	if err != nil {
		f.t.Fatalf("%s: read protected accepted-time floor: %v", label, err)
	}
	return primary.UTC(), protected.AcceptedAt.UTC()
}

// pollRows returns the committed allow rows with one action and reason.
func (f *durablePollFixture) pollRows(action, reason string) []svc.AuditEvent {
	f.t.Helper()
	var rows []svc.AuditEvent
	for _, e := range f.g.primaryRows("durable poll tuple", action) {
		if e.Outcome == "allow" && e.Reason == reason {
			rows = append(rows, e)
		}
	}
	return rows
}

func (f *durablePollFixture) providerDenials() []svc.AuditEvent {
	f.t.Helper()
	var rows []svc.AuditEvent
	for _, e := range f.g.primaryRows("durable provider outage", "discord.provider") {
		if e.Outcome == "deny" && e.Reason == "provider_unavailable" {
			rows = append(rows, e)
		}
	}
	return rows
}

func (f *durablePollFixture) requireNoIssuedState(label string) {
	f.t.Helper()
	var accounts, tokens int
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT (SELECT count(*) FROM public.v2_accounts), (SELECT count(*) FROM public.v2_tokens)`).Scan(&accounts, &tokens); err != nil {
		f.t.Fatalf("%s: inspect issuance state: %v", label, err)
	}
	if accounts != 0 || tokens != 0 {
		f.t.Fatalf("%s created %d accounts and %d tokens, want no issuance state", label, accounts, tokens)
	}
}

// refuseAudit installs a trigger that rejects one audit tuple inside the commit.
func (f *durablePollFixture) refuseAudit(name, action, reason string) {
	f.t.Helper()
	f.exec(`CREATE FUNCTION public.` + name + `() RETURNS trigger LANGUAGE plpgsql AS $$BEGIN IF convert_from(NEW.event_body,'UTF8')::jsonb->>'Action'='` + action +
		`' AND convert_from(NEW.event_body,'UTF8')::jsonb->>'Reason'='` + reason + `' THEN RAISE EXCEPTION 'injected audit failure'; END IF; RETURN NEW; END$$`)
	f.exec(`CREATE TRIGGER ` + name + ` BEFORE INSERT ON public.v2_audit_events FOR EACH ROW EXECUTE FUNCTION public.` + name + `()`)
}

func (f *durablePollFixture) dropRefusal(name string) {
	f.t.Helper()
	f.exec(`DROP TRIGGER ` + name + ` ON public.v2_audit_events`)
	f.exec(`DROP FUNCTION public.` + name + `()`)
}

// availableClaim creates a claim and runs the browser and local confirmation steps.
func (f *durablePollFixture) availableClaim(code string) *testClaim {
	f.t.Helper()
	c := f.h.create(durableConfirmStart, durableConfirmCode)
	f.h.bind(c, c.start, http.StatusSeeOther)
	f.h.callback(c, code, c.cookie)
	f.h.check(f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
	f.requirePhase("local confirmation", c.ID, svc.DiscordAvailable)
	return c
}

// approvedClaim advances an exchanged claim through the decision endpoint.
func (f *durablePollFixture) approveClaim(c *testClaim) {
	f.t.Helper()
	c.token = f.h.view(c.cookie, qaAccount)
	f.h.check(f.h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie), http.StatusNoContent)
}

// TestDurablePollReservationPrecedesRedemption: the claimed row and the Exchanging
// phase are durable before the provider stub is reached, and the verified
// identity row joins the same request.
func TestDurablePollReservationPrecedesRedemption(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-order")
	epoch := f.epochOf(c.ID)
	claimedID := claimSubjectHex(c.ID)

	redeemed := 0
	f.probe = func() {
		redeemed++
		f.requirePhase("provider entry", c.ID, svc.DiscordExchanging)
		if n := len(f.pollRows("discord.poll", "claimed")); n != 1 {
			f.t.Fatalf("provider entry saw %d committed claimed rows, want 1", n)
		}
	}
	w := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.h.check(w, http.StatusAccepted)
	if redeemed != 1 {
		t.Fatalf("winning poll reached the provider %d times, want 1", redeemed)
	}
	claimed := f.pollRows("discord.poll", "claimed")
	if len(claimed) != 1 || claimed[0].RequestID != w.Header().Get("X-Request-ID") || claimed[0].Actor != claimedID || claimed[0].Subject != claimedID {
		t.Fatalf("durable claimed rows = %+v, want one C->C row for request %q", claimed, w.Header().Get("X-Request-ID"))
	}
	identity := f.pollRows("discord.provider", "identity_verified")
	if len(identity) != 1 || identity[0].RequestID != w.Header().Get("X-Request-ID") || identity[0].Actor != durableDecisionActor(epoch, qaAccount) || identity[0].Subject != claimedID {
		t.Fatalf("durable identity rows = %+v, want one D->C row for request %q", identity, w.Header().Get("X-Request-ID"))
	}
	f.requirePhase("winning poll", c.ID, svc.DiscordAwaitingApproval)
}

// TestDurablePollConcurrentWinnerIsSingle: overlapping polls against one durable
// claim produce one provider exchange and one claimed row.
func TestDurablePollConcurrentWinnerIsSingle(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-single")
	body := jsonText(f.h.proof(c, nil, false))
	const attempts = 6
	statuses := make(chan int, attempts)
	start := make(chan struct{})
	var wg sync.WaitGroup
	for range attempts {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			statuses <- f.h.request("POST", qaPoll, body, "").Code
		}()
	}
	close(start)
	wg.Wait()
	close(statuses)
	for code := range statuses {
		if code != http.StatusAccepted && code != http.StatusUnauthorized {
			t.Fatalf("durable overlapping poll returned status %d, want 202 or 401", code)
		}
	}
	if n := len(f.pollRows("discord.poll", "claimed")); n != 1 {
		t.Fatalf("durable overlapping polls committed %d claimed rows, want 1", n)
	}
	if n := f.h.tokenCalls.Load(); n != 1 {
		t.Fatalf("durable overlapping polls made %d provider exchanges, want 1", n)
	}
}

// TestDurablePollReservationFailureRunsNoProviderWork: a refused claimed commit
// performs no provider work, returns the generic 503, and rolls the phase back
// across a restart.
func TestDurablePollReservationFailureRunsNoProviderWork(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-refused")
	f.probe = func() { f.t.Error("provider reached after a refused reservation commit") }

	f.refuseAudit("refuse_poll_claimed", "discord.poll", "claimed")
	failed := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.dropRefusal("refuse_poll_claimed")
	f.h.requireNotReady(failed)
	if f.h.tokenCalls.Load() != 0 || f.h.identityCalls.Load() != 0 {
		t.Fatalf("refused reservation reached the provider: %d redemptions, %d identity lookups", f.h.tokenCalls.Load(), f.h.identityCalls.Load())
	}
	if n := len(f.pollRows("discord.poll", "claimed")); n != 0 {
		t.Fatalf("refused reservation left %d committed claimed rows", n)
	}
	if f.store.Ready(f.ctx) {
		t.Fatal("failed mandatory audit commit left durable admission open")
	}
	f.restartStore("refused reservation")
	f.requirePhase("restarted refused reservation", c.ID, svc.DiscordAvailable)
}

// TestDurablePollIdentityFailureNeverRedeemsTwice: when the verified identity
// cannot commit, the code is not redeemed again by any later poll.
func TestDurablePollIdentityFailureNeverRedeemsTwice(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-identity")

	f.refuseAudit("refuse_poll_identity", "discord.provider", "identity_verified")
	failed := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.dropRefusal("refuse_poll_identity")
	f.h.requireNotReady(failed)
	if f.h.tokenCalls.Load() != 1 || f.h.identityCalls.Load() != 1 {
		t.Fatalf("identity failure made %d redemptions and %d lookups, want 1 and 1", f.h.tokenCalls.Load(), f.h.identityCalls.Load())
	}
	if n := len(f.pollRows("discord.provider", "identity_verified")); n != 0 {
		t.Fatalf("refused identity write left %d committed identity rows", n)
	}
	f.restartStore("identity failure")
	f.rewire()
	f.requirePhase("restarted identity failure", c.ID, svc.DiscordExchanging)

	// The retry runs through the reopened repository and a flow built over it. The
	// claim keeps the epoch of the flow that exchanged it, so the new flow refuses
	// it as spent and terminates it. That terminal phase is what blocks a second
	// redemption.
	again := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.h.check(again, http.StatusUnauthorized)
	if f.h.tokenCalls.Load() != 1 || f.h.identityCalls.Load() != 1 {
		t.Fatalf("retry after restart repeated provider work: %d redemptions, %d lookups", f.h.tokenCalls.Load(), f.h.identityCalls.Load())
	}
	f.requirePhase("retry after restart", c.ID, svc.DiscordTerminal)
}

// TestDurablePollCheckpointFaultRunsNoProviderWork: a protected-checkpoint fault
// after the claimed row's SQL commit fails the winning poll before any redemption.
// The committed reservation and its one claimed row remain, the code is never
// redeemed, and a retry after restart cannot redeem it either.
func TestDurablePollCheckpointFaultRunsNoProviderWork(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-checkpoint")
	f.probe = func() { f.t.Error("provider reached after a protected-checkpoint fault") }

	f.checkpoint.armed.Store(true)
	failed := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.checkpoint.armed.Store(false)
	f.h.requireNotReady(failed)
	if f.h.tokenCalls.Load() != 0 || f.h.identityCalls.Load() != 0 {
		t.Fatalf("checkpoint fault reached the provider: %d redemptions, %d identity lookups", f.h.tokenCalls.Load(), f.h.identityCalls.Load())
	}
	f.requirePhase("checkpoint fault after claimed commit", c.ID, svc.DiscordExchanging)
	if n := len(f.pollRows("discord.poll", "claimed")); n != 1 {
		t.Fatalf("checkpoint fault left %d committed claimed rows, want 1", n)
	}
	if f.store.Ready(f.ctx) {
		t.Fatal("protected-checkpoint fault left durable admission open")
	}

	f.restartStore("checkpoint fault")
	f.rewire()
	again := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.h.check(again, http.StatusUnauthorized)
	if f.h.tokenCalls.Load() != 0 || f.h.identityCalls.Load() != 0 {
		t.Fatalf("retry after checkpoint fault redeemed the code: %d redemptions, %d identity lookups", f.h.tokenCalls.Load(), f.h.identityCalls.Load())
	}
	f.requirePhase("retry after checkpoint fault", c.ID, svc.DiscordTerminal)
}

// TestDurablePollIssuingFailureRunsNoMembershipOrCredentials: a refused issuing
// reservation performs no membership work, issues no credentials and leaves the
// claim approved for the rolled-back state.
func TestDurablePollIssuingFailureRunsNoMembershipOrCredentials(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-poll-issuing")
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
	f.approveClaim(c)
	f.requirePhase("approval", c.ID, svc.DiscordApproved)

	f.refuseAudit("refuse_poll_issuing", "discord.poll", "issuing")
	failed := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.dropRefusal("refuse_poll_issuing")
	// A refused mandatory commit fences admission in the durable repository.
	if f.store.Ready(f.ctx) {
		t.Fatal("refused issuing reservation did not fail the mandatory audit commit")
	}
	f.h.requireNotReady(failed)
	if strings.Contains(failed.Body.String(), "access_token") || failed.Header().Get("Set-Cookie") != "" {
		t.Fatal("refused issuing reservation returned credentials")
	}
	if f.h.memberCalls.Load() != 0 {
		t.Fatalf("refused issuing reservation ran %d membership checks, want 0", f.h.memberCalls.Load())
	}
	if n := len(f.pollRows("discord.poll", "issuing")); n != 0 {
		t.Fatalf("refused issuing reservation left %d committed issuing rows", n)
	}
	f.restartStore("issuing failure")
	f.requirePhase("restarted issuing failure", c.ID, svc.DiscordApproved)
}

// TestDurablePollWaitingPollsWriteNoRows: waiting polls in the staged and
// awaiting-approval phases return empty 202 and append no durable row, and a
// rejected browser-start quota appends none.
func TestDurablePollWaitingPollsWriteNoRows(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.h.create(durableConfirmStart, durableConfirmCode)
	f.h.bind(c, c.start, http.StatusSeeOther)
	f.h.callback(c, "qa-durable-poll-waiting", c.cookie)
	before := f.rowCount()
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
	if f.rowCount() != before {
		t.Fatal("waiting poll before local confirmation appended a durable row")
	}

	f.h.check(f.h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), http.StatusOK)
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
	f.requirePhase("winning poll", c.ID, svc.DiscordAwaitingApproval)
	before = f.rowCount()
	f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
	if f.rowCount() != before {
		t.Fatal("waiting poll during approval appended a durable row")
	}

	sameSource := func(r *http.Request) {
		r.RemoteAddr = "192.0.2.111:1234"
		r.Header.Set("X-Forwarded-For", "198.51.100.78")
	}
	for range 12 {
		f.h.check(f.h.request("GET", qaStart, "", "", sameSource), http.StatusOK)
	}
	before = f.rowCount()
	f.h.check(f.h.request("GET", qaStart, "", "", sameSource), http.StatusTooManyRequests)
	if f.rowCount() != before {
		t.Fatal("quota rejection appended a durable row")
	}
}

func TestDurableFirstSignInThenReturningRefreshAuditsClaimAndCheckpointBoundary(t *testing.T) {
	f := newDurablePollFixture(t)
	remember := true
	claim := f.h.approved(&remember)
	w := f.h.request("POST", qaPoll, jsonText(f.h.proof(claim, &remember, false)), "")
	f.h.check(w, http.StatusCreated)
	session := dto[svc.AuthResult](t, w)
	if session.RefreshToken == "" || session.AccessToken == "" {
		t.Fatal("durable first sign-in did not return remembered credentials")
	}
	key := qaDeviceKey(false)
	w = f.h.request("POST", qaChallenge, jsonText(map[string]string{"operation": "refresh", "devicePublicKey": b64(key.Public().(ed25519.PublicKey))}), "")
	f.h.check(w, http.StatusCreated)
	challenge := dto[testClaim](t, w)
	f.h.discord.check = func(context.Context, string) error {
		f.requirePhase("refresh provider entry", challenge.ID, svc.DiscordTerminal)
		if n := len(f.pollRows("refresh.claim", "spent")); n != 1 {
			t.Errorf("refresh provider entry saw %d committed spend rows, want 1", n)
		}
		var primaryFloor time.Time
		if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT accepted_at FROM public.v2_service_state WHERE singleton`).Scan(&primaryFloor); err != nil {
			t.Errorf("read primary accepted-time floor at membership entry: %v", err)
		}
		protected, err := f.checkpoint.LoadProtected(f.ctx)
		if err != nil || !primaryFloor.Equal(f.h.clock.nowTime().Truncate(time.Microsecond)) || !protected.AcceptedAt.Equal(primaryFloor) {
			t.Errorf("membership entry floors primary=%s protected=%s err=%v", primaryFloor, protected.AcceptedAt, err)
		}
		for label, token := range map[string]string{"predecessor": session.RefreshToken, "linked access": session.AccessToken} {
			digest := sha256.Sum256(decodedBrowser(t, token))
			var count int
			if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_tokens WHERE token_digest=$1`, digest[:]).Scan(&count); err != nil || count != 1 {
				t.Errorf("%s at membership entry count=%d err=%v, want intact", label, count, err)
			}
		}
		return nil
	}
	contextDigest := sha256.Sum256(decodedBrowser(t, session.RefreshToken))
	proof := proofGolden{Issuer: f.h.cfg.ProofIssuer, Audience: f.h.cfg.ProofAudience, Operation: "refresh",
		ID: challenge.ID, Nonce: challenge.Nonce, State: challenge.State, Expiry: challenge.Expiry,
		Context: b64(contextDigest[:]), Ed25519Public: b64(key.Public().(ed25519.PublicKey))}
	proof.Signature = b64(ed25519.Sign(key, proofMessage(t, proof)))
	w = f.h.request("POST", qaRefresh, refreshWire(proof, session.RefreshToken), "")
	checkV2Wire(t, w, 200, "", 0)
	rotated := dto[svc.AuthResult](t, w)
	if rotated.RefreshToken == "" || rotated.RefreshToken == session.RefreshToken || rotated.AccessToken == "" {
		t.Fatal("durable returning refresh did not rotate credentials")
	}
	rows := f.g.primaryRows("durable refresh claim", "refresh.claim")
	found := false
	for _, row := range rows {
		if row.Outcome == "allow" && row.Reason == "spent" && row.RequestID == w.Header().Get("X-Request-ID") {
			found = true
		}
	}
	if !found {
		t.Fatal("durable refresh did not commit its correlated challenge-spend audit")
	}
	_, oldBody := durableRefreshRequest(f, session.RefreshToken, key)
	checkV2Wire(t, f.h.request("POST", qaRefresh, oldBody, ""), 401, "authentication_failed", 301)
	secondChallenge, secondBody := durableRefreshRequest(f, rotated.RefreshToken, key)
	f.h.discord.check = func(context.Context, string) error {
		f.requirePhase("checkpoint fault provider entry", secondChallenge.ID, svc.DiscordTerminal)
		f.checkpoint.armed.Store(true)
		return nil
	}
	w = f.h.request("POST", qaRefresh, secondBody, "")
	checkV2Wire(t, w, 500, "refresh_outcome_unknown", 301)
	if w.Header().Get("Retry-After") != "" {
		t.Fatal("uncertain rotation advertised Retry-After")
	}
	if !f.checkpoint.fired.Load() || !f.store.AdmissionClosed() {
		t.Fatalf("rotation fault fired=%v admission closed=%v", f.checkpoint.fired.Load(), f.store.AdmissionClosed())
	}
	oldDigest := sha256.Sum256(decodedBrowser(t, rotated.RefreshToken))
	var active, retired, refreshRows int
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_tokens WHERE token_digest=$1`, oldDigest[:]).Scan(&active); err != nil {
		t.Fatal("inspect committed rotation active predecessor")
	}
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_token_tombstones WHERE token_digest=$1`, oldDigest[:]).Scan(&retired); err != nil {
		t.Fatal("inspect committed rotation retired predecessor")
	}
	if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_tokens WHERE account_id=$1 AND kind=2`, qaAccount).Scan(&refreshRows); err != nil || active != 0 || retired != 1 || refreshRows != 1 {
		t.Fatalf("checkpoint boundary SQL state activeOld=%d retiredOld=%d refreshRows=%d err=%v", active, retired, refreshRows, err)
	}
}

func TestDurableRefreshClaimCheckpointFaultSpendsBeforeProvider(t *testing.T) {
	f := newDurablePollFixture(t)
	session := durableRememberedSession(f)
	key := qaDeviceKey(false)
	challenge, body := durableRefreshRequest(f, session.RefreshToken, key)
	f.checkpoint.armed.Store(true)
	var membershipCalls int
	f.h.discord.check = func(context.Context, string) error {
		membershipCalls++
		return nil
	}
	w := f.h.request("POST", qaRefresh, body, "")
	checkV2Wire(t, w, 503, "refresh_not_committed", 602)
	if w.Header().Get("Retry-After") != "1" || membershipCalls != 0 {
		t.Fatalf("checkpoint fault Retry-After=%q membership calls=%d", w.Header().Get("Retry-After"), membershipCalls)
	}
	f.requirePhase("checkpoint fault", challenge.ID, svc.DiscordTerminal)
	rows := f.g.primaryRows("refresh claim checkpoint fault", "refresh.claim")
	found := false
	for _, row := range rows {
		if row.Outcome == "allow" && row.Reason == "spent" && row.RequestID == w.Header().Get("X-Request-ID") {
			found = true
		}
	}
	if !found {
		t.Fatal("checkpoint fault lost the durably committed refresh spend audit")
	}
	if !f.store.AdmissionClosed() {
		t.Fatal("spend checkpoint fault did not fence admission")
	}
}

func TestDurableRefreshNewerFloorPrecedesRotationAndRegressionIsRejected(t *testing.T) {
	t.Run("newer", func(t *testing.T) {
		f := newDurablePollFixture(t)
		session := durableRememberedSession(f)
		utc, mono := 1, 1
		f.h.clock.set(&utc, &mono)
		key := qaDeviceKey(false)
		challenge, body := durableRefreshRequest(f, session.RefreshToken, key)
		f.h.discord.check = func(context.Context, string) error {
			f.requirePhase("newer floor membership entry", challenge.ID, svc.DiscordTerminal)
			primary, protected := f.acceptedFloors("newer floor membership entry")
			want := qaUTC.Add(time.Second).Truncate(time.Microsecond)
			if !primary.Equal(want) || !protected.Equal(want) {
				t.Errorf("membership entry floors primary=%s protected=%s, want %s", primary, protected, want)
			}
			for _, token := range []string{session.RefreshToken, session.AccessToken} {
				digest := sha256.Sum256(decodedBrowser(t, token))
				var count int
				if err := f.g.primaryDB.QueryRowContext(f.ctx, `SELECT count(*) FROM public.v2_tokens WHERE token_digest=$1`, digest[:]).Scan(&count); err != nil || count != 1 {
					t.Errorf("predecessor/linked access missing at membership entry: count=%d err=%v", count, err)
				}
			}
			laterUTC, laterMono := 2, 2
			f.h.clock.set(&laterUTC, &laterMono)
			return nil
		}
		w := f.h.request("POST", qaRefresh, body, "")
		checkV2Wire(t, w, 200, "", 0)
		primary, protected := f.acceptedFloors("after rotation")
		want := qaUTC.Add(2 * time.Second).Truncate(time.Microsecond)
		if !primary.Equal(want) || !protected.Equal(want) {
			t.Fatalf("post-rotation floors primary=%s protected=%s, want %s", primary, protected, want)
		}
	})

	t.Run("regressed primary and protected floors", func(t *testing.T) {
		f := newDurablePollFixture(t)
		durableRememberedSession(f)
		primary, protected := f.acceptedFloors("before regression")
		if !primary.Equal(protected) || primary.IsZero() {
			t.Fatalf("initial primary=%s protected=%s floors are not established", primary, protected)
		}
		accept := func(lower time.Time) error {
			return f.store.V2Repository().UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
				return tx.AcceptTime(svc.V2Time{Lower: lower, Upper: lower, Epoch: "durable-floor-test"})
			})
		}
		if err := accept(primary); err != nil {
			t.Fatalf("equal durable floor rejected: %v", err)
		}
		newer := primary.Add(time.Second)
		if err := accept(newer); err != nil {
			t.Fatalf("newer durable floor rejected: %v", err)
		}
		primary, protected = f.acceptedFloors("after newer floor")
		if !primary.Equal(newer) || !protected.Equal(newer) {
			t.Fatalf("newer floors primary=%s protected=%s, want %s", primary, protected, newer)
		}
		if err := accept(newer.Add(-time.Millisecond)); err == nil {
			t.Fatal("regressed durable floor accepted")
		}
		afterPrimary, afterProtected := f.acceptedFloors("after rejected regression")
		if !afterPrimary.Equal(newer) || !afterProtected.Equal(newer) {
			t.Fatalf("regression changed primary=%s protected=%s floors", afterPrimary, afterProtected)
		}
	})
	t.Run("refresh request below the durable floors", func(t *testing.T) {
		f := newDurablePollFixture(t)
		session := durableRememberedSession(f)
		challenge, body := durableRefreshRequest(f, session.RefreshToken, qaDeviceKey(false))
		primary, _ := f.acceptedFloors("before raising the floor")
		floor := primary.Add(30 * time.Second)
		if err := f.store.V2Repository().UpdateV2(f.ctx, func(tx svc.V2Transaction) error {
			return tx.AcceptTime(svc.V2Time{Lower: floor, Upper: floor, Epoch: "durable-floor-test"})
		}); err != nil {
			t.Fatalf("raise durable floor: %v", err)
		}
		var calls atomic.Int32
		f.h.discord.check = func(context.Context, string) error { calls.Add(1); return nil }
		checkV2Wire(t, f.h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
		if calls.Load() != 0 {
			t.Fatalf("membership ran %d times below the durable floor", calls.Load())
		}
		// Unspent and unadvanced. As for every refused visit, the durable store
		// also closes admission until it is reconciled.
		f.requirePhase("below the floor", challenge.ID, svc.DiscordPhase(0))
		afterPrimary, afterProtected := f.acceptedFloors("after the refused refresh")
		if !afterPrimary.Equal(floor) || !afterProtected.Equal(floor) {
			t.Fatalf("floors primary=%s protected=%s, want %s", afterPrimary, afterProtected, floor)
		}
		if !f.store.AdmissionClosed() {
			t.Fatal("admission stayed open after a refresh below the durable floor")
		}
	})
}

func TestDurableProviderOutagesCommitTerminalStateAndAudit(t *testing.T) {
	t.Run("redemption", func(t *testing.T) {
		f := newDurablePollFixture(t)
		c := f.availableClaim("qa-durable-provider-redemption")
		f.h.tokenOutcome = "server_error"
		w := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
		f.h.requireNotReady(w)
		if w.Header().Get("Retry-After") != "10" {
			t.Fatalf("redemption outage Retry-After = %q, want 10", w.Header().Get("Retry-After"))
		}
		rows := f.providerDenials()
		if len(rows) != 1 || rows[0].RequestID != w.Header().Get("X-Request-ID") || rows[0].Actor != claimSubjectHex(c.ID) || rows[0].Subject != claimSubjectHex(c.ID) {
			t.Fatalf("redemption outage rows = %+v, want one correlated C->C denial", rows)
		}
		f.requirePhase("redemption outage", c.ID, svc.DiscordTerminal)
		f.requireNoIssuedState("redemption outage")
	})
	t.Run("identity", func(t *testing.T) {
		f := newDurablePollFixture(t)
		c := f.availableClaim("qa-durable-provider-identity")
		f.h.identityOutcome = "server_error"
		w := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
		f.h.requireNotReady(w)
		if w.Header().Get("Retry-After") != "10" {
			t.Fatalf("identity outage Retry-After = %q, want 10", w.Header().Get("Retry-After"))
		}
		rows := f.providerDenials()
		if len(rows) != 1 || rows[0].RequestID != w.Header().Get("X-Request-ID") || rows[0].Actor != claimSubjectHex(c.ID) || rows[0].Subject != claimSubjectHex(c.ID) {
			t.Fatalf("identity outage rows = %+v, want one correlated C->C denial", rows)
		}
		f.requirePhase("identity outage", c.ID, svc.DiscordTerminal)
		f.requireNoIssuedState("identity outage")
	})
	t.Run("membership", func(t *testing.T) {
		f := newDurablePollFixture(t)
		c := f.availableClaim("qa-durable-provider-membership")
		f.h.check(f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), ""), http.StatusAccepted)
		f.approveClaim(c)
		f.h.membershipOutcome = "server_error"
		w := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
		f.h.requireNotReady(w)
		if w.Header().Get("Retry-After") != "10" {
			t.Fatalf("membership outage Retry-After = %q, want 10", w.Header().Get("Retry-After"))
		}
		rows := f.providerDenials()
		if len(rows) != 1 || rows[0].RequestID != w.Header().Get("X-Request-ID") || rows[0].Actor != durableDecisionActor(f.epochOf(c.ID), qaAccount) || rows[0].Subject != claimSubjectHex(c.ID) {
			t.Fatalf("membership outage rows = %+v, want one correlated D->C denial", rows)
		}
		f.requirePhase("membership outage", c.ID, svc.DiscordTerminal)
		f.requireNoIssuedState("membership outage")
	})
}

func TestDurableProviderAuditRefusalReturnsGenericAndRecoversDenial(t *testing.T) {
	f := newDurablePollFixture(t)
	c := f.availableClaim("qa-durable-provider-refusal")
	f.h.tokenOutcome = "server_error"
	f.refuseAudit("refuse_provider_outage", "discord.provider", "provider_unavailable")
	w := f.h.request("POST", qaPoll, jsonText(f.h.proof(c, nil, false)), "")
	f.dropRefusal("refuse_provider_outage")
	f.h.requireNotReady(w)
	if got := w.Header().Get("Retry-After"); got != "1" {
		t.Fatalf("uncommitted provider denial Retry-After = %q, want exact generic value 1", got)
	}
	if f.store.Ready(f.ctx) {
		t.Fatal("terminal audit refusal did not fence the durable store")
	}
	f.restartStore("provider denial journal recovery")
	rows := f.providerDenials()
	if len(rows) != 1 || rows[0].RequestID != w.Header().Get("X-Request-ID") {
		t.Fatalf("recovered provider denial rows = %+v, want one correlated journal record", rows)
	}
	f.requirePhase("journal recovered attempted denial", c.ID, svc.DiscordExchanging)
}
