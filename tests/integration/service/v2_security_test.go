package service_test

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestV2RefreshProofGoldens(t *testing.T) {
	f := loadBrowserGolden[struct {
		Golden []proofGolden
		Tests  []struct {
			Name, Operation string
			Checks          []struct {
				Mutation string
				Status   int
				Resign   bool
			}
		}
	}](t, "proofs")
	var golden proofGolden
	for _, p := range f.Golden {
		if p.Operation == "refresh" {
			golden = p
		}
	}
	if hex.EncodeToString(proofMessage(t, golden)) != golden.Transcript {
		t.Fatal("fixed refresh transcript differs")
	}
	for _, v := range f.Tests {
		if v.Operation != "refresh" {
			continue
		}
		t.Run(v.Name, func(t *testing.T) {
			h := newAuthTest(t)
			h.issueSession(true, "new")
			p := golden
			signer := qaDeviceKey(false)
			for _, check := range v.Checks {
				if check.Resign {
					p.Ed25519Public = b64(signer.Public().(ed25519.PublicKey))
					p.Signature = b64(ed25519.Sign(signer, proofMessage(t, p)))
					break
				}
			}
			c := h.refreshChallenge(signer)
			public := decodedBrowser(t, p.Ed25519Public)
			h.repo.mu.Lock()
			row := h.repo.browser[c.ID]
			delete(h.repo.browser, c.ID)
			row.ID, row.State, row.Nonce = p.ID, p.State, decodedBrowser(t, p.Nonce)
			row.Issuer, row.Audience, row.PublicKey = p.Issuer, p.Audience, [32]byte(public)
			h.repo.browser[p.ID] = row
			account := h.repo.v2[qaAccount]
			account.Device.PublicKey = public
			account.Refresh.Digest = sha256.Sum256(decodedBrowser(t, p.Predecessor))
			h.repo.v2[qaAccount] = account
			h.repo.mu.Unlock()
			for _, check := range v.Checks {
				candidate := p
				switch check.Mutation {
				case "predecessor":
					candidate.Context = sha64("different predecessor")
					if check.Resign {
						candidate.Signature = b64(ed25519.Sign(signer, proofMessage(t, candidate)))
					} else {
						candidate.Predecessor = b64(make([]byte, 32))
					}
				case "monotonic":
					utc, elapsed := 119, 120
					h.clock.set(&utc, &elapsed)
				case "accept", "replay":
				default:
					t.Fatalf("unhandled refresh proof %s", check.Mutation)
				}
				w := h.request("POST", qaRefresh, refreshWire(candidate, candidate.Predecessor), "")
				checkV2Wire(t, w, check.Status, "", 0)
				if check.Status == 200 {
					h.sessionShape(w, true)
				}
			}
		})
	}
}

func TestV2RefreshRejectsWrongDeviceAndDoesNotSpendOnInvalidProof(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	wrong, right := qaDeviceKey(true), qaDeviceKey(false)
	c := h.refreshChallenge(right)
	legitimate := h.refreshProof(c, s.RefreshToken, right)
	checkV2Wire(t, h.request("POST", qaRefresh, refreshWire(h.refreshProof(c, s.RefreshToken, wrong), s.RefreshToken), ""), 401, "authentication_failed", 301)
	checkV2Wire(t, h.request("POST", qaRefresh, h.refreshBody(s.RefreshToken, wrong), ""), 401, "authentication_failed", 301)
	discord := h.create(qaStartCode, qaConfirmCode)
	crossOperation := h.refreshProof(*discord, s.RefreshToken, right)
	crossOperation.Operation = "discord"
	crossOperation.Signature = b64(ed25519.Sign(right, proofMessage(t, crossOperation)))
	checkV2Wire(t, h.request("POST", qaRefresh, refreshWire(crossOperation, s.RefreshToken), ""), 401, "authentication_failed", 301)
	if h.repo.browser[discord.ID].Phase == svc.DiscordTerminal {
		t.Fatal("invalid refresh terminalized a live Discord challenge")
	}
	checkV2Wire(t, h.request("POST", qaRefresh, refreshWire(legitimate, s.RefreshToken), ""), 200, "", 0)
}

func TestV2RefreshConcurrentPredecessorHasOneWinner(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	first, other := h.refreshBody(s.RefreshToken, key), h.refreshBody(s.RefreshToken, key)
	inProvider, proceed := make(chan struct{}), make(chan struct{})
	calls := atomic.Int32{}
	h.repo.v2Spent = make(chan string, 2)
	h.discord.check = func(ctx context.Context, _ string) error {
		if calls.Add(1) != 1 {
			return nil
		}
		close(inProvider)
		select {
		case <-proceed:
			return nil
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	requestFirst, wFirst := h.req("POST", qaRefresh, first, "", nil)
	requestOther, wOther := h.req("POST", qaRefresh, other, "", nil)
	done := make(chan *httptest.ResponseRecorder, 2)
	handler := h.server.QAHandler()
	go func() { handler.ServeHTTP(wFirst, requestFirst); done <- wFirst }()
	receive(t, inProvider)
	receive(t, h.repo.v2Spent)
	checkV2Wire(t, h.request("POST", qaRefresh, first, ""), 401, "authentication_failed", 301)
	go func() { handler.ServeHTTP(wOther, requestOther); done <- wOther }()
	receive(t, h.repo.v2Spent)
	close(proceed)
	receive(t, done)
	receive(t, done)
	checkV2Wire(t, wFirst, 200, "", 0)
	checkV2Wire(t, wOther, 401, "authentication_failed", 301)
	h.sessionShape(wFirst, true)
	checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 401, "unauthenticated", 302)
	checkV2Wire(t, h.refresh(dto[svc.AuthResult](t, wFirst).RefreshToken), 200, "", 0)
}

func TestV2RefreshDistinguishesRollbackFromUnknownCommit(t *testing.T) {
	for _, fault := range []string{"rollback", "unknown", "audit"} {
		t.Run(fault, func(t *testing.T) {
			h := newAuthTest(t)
			s := h.issueSession(true, "new")
			body := h.refreshBody(s.RefreshToken, qaDeviceKey(false))
			h.repo.v2CommitFault = fault
			if fault == "audit" {
				// The challenge spend has its own mandatory audit. Refuse the
				// rotation audit only after the spend transaction commits.
				h.discord.check = func(context.Context, string) error {
					h.repo.audit.SetUnavailable(true)
					return nil
				}
			}
			w := h.request("POST", qaRefresh, body, "")
			h.discord.check = nil
			if fault == "unknown" {
				checkV2Wire(t, w, 500, "refresh_outcome_unknown", 301)
			} else {
				checkV2Wire(t, w, 503, "refresh_not_committed", 602)
			}
			h.repo.v2CommitFault = ""
			h.repo.setAuditUnavailable(h.t, false)
			checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 401, "authentication_failed", 301)
			if fault == "unknown" {
				checkV2Wire(t, h.refresh(s.RefreshToken), 401, "authentication_failed", 301)
				checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 401, "unauthenticated", 302)
			} else {
				checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 200, "", 0)
				checkV2Wire(t, h.refresh(s.RefreshToken), 200, "", 0)
			}
		})
	}
}

func TestV2RefreshClaimAuditsSpendBeforeMembershipAndChecksAcceptedFloor(t *testing.T) {
	for _, tc := range []struct {
		name  string
		floor func(time.Time) time.Time
		want  int
	}{
		{"equal", func(now time.Time) time.Time { return now }, 200},
		{"newer", func(now time.Time) time.Time { return now.Add(-time.Second) }, 200},
		{"regressed", func(now time.Time) time.Time { return now.Add(time.Second) }, 503},
	} {
		t.Run(tc.name, func(t *testing.T) {
			h := newAuthTest(t)
			session := h.issueSession(true, "new")
			challenge := h.refreshChallenge(qaDeviceKey(false))
			proof := h.refreshProof(challenge, session.RefreshToken, qaDeviceKey(false))
			body := refreshWire(proof, session.RefreshToken)
			h.repo.mu.Lock()
			now, _ := h.clock.now()
			beforeFloor := tc.floor(now)
			h.repo.v2Floor = beforeFloor
			h.repo.mu.Unlock()
			h.discord.check = func(context.Context, string) error {
				h.repo.mu.Lock()
				defer h.repo.mu.Unlock()
				claim := h.repo.browser[challenge.ID]
				rows := 0
				for _, row := range h.repo.browserLog {
					if row.Action == "refresh.claim" && row.Outcome == "allow" && row.Reason == "spent" {
						rows++
					}
				}
				if claim.Phase != svc.DiscordTerminal || rows != 1 {
					t.Errorf("membership began before committed spend: phase=%v rows=%d", claim.Phase, rows)
				}
				return nil
			}
			w := h.request("POST", qaRefresh, body, "")
			if tc.want == 200 {
				checkV2Wire(t, w, 200, "", 0)
				wantFloor := beforeFloor
				if tc.name == "newer" {
					wantFloor = now
				}
				if !h.repo.v2Floor.Equal(wantFloor) {
					t.Fatalf("accepted-time floor = %s, want %s", h.repo.v2Floor, wantFloor)
				}
				rows := 0
				for _, row := range h.repo.browserLog {
					if row.Action == "refresh.claim" && row.Outcome == "allow" && row.Reason == "spent" {
						rows++
					}
				}
				if rows != 1 || h.discord.check == nil {
					t.Fatalf("successful refresh rows=%d", rows)
				}
			} else {
				checkV2Wire(t, w, 503, "refresh_not_committed", 602)
				if !h.repo.v2Floor.Equal(beforeFloor) {
					t.Fatalf("regressed request changed floor: %s to %s", beforeFloor, h.repo.v2Floor)
				}
				if h.repo.browser[challenge.ID].Phase == svc.DiscordTerminal {
					t.Fatal("regressed floor spent the challenge")
				}
			}
		})
	}
}

func TestV2RefreshClaimAuditRefusalRollsBackAndSkipsMembership(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	challenge := h.refreshChallenge(qaDeviceKey(false))
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, qaDeviceKey(false)), session.RefreshToken)
	h.repo.refuseAuditAction = "refresh.claim"
	var calls atomic.Int32
	h.discord.check = func(context.Context, string) error { calls.Add(1); return nil }
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
	if calls.Load() != 0 || h.repo.browser[challenge.ID].Phase == svc.DiscordTerminal {
		t.Fatalf("refused spend reached membership or terminalized challenge: calls=%d phase=%v", calls.Load(), h.repo.browser[challenge.ID].Phase)
	}
	a := h.repo.v2[qaAccount]
	linked := false
	for _, access := range a.Access {
		if access.Digest == a.Refresh.LinkedAccess && !access.IssuedAt.IsZero() {
			linked = true
		}
	}
	if a.Refresh.Digest != sha256.Sum256(decodedBrowser(t, session.RefreshToken)) || !linked {
		t.Fatal("refused spend changed predecessor or linked access")
	}
}

func TestV2RefreshPreVisitFailuresUseExpiryAndCommitCertainty(t *testing.T) {
	t.Run("expiry while repository visit is unavailable", func(t *testing.T) {
		h := newAuthTest(t)
		session := h.issueSession(true, "new")
		key := qaDeviceKey(false)
		challenge := h.refreshChallenge(key)
		body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
		h.repo.updateV2BeforeHook = func(context.Context) error {
			h.clock.set(ptrInt(121), ptrInt(121))
			return svc.ErrV2NotCommitted
		}
		checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 401, "authentication_failed", 301)
	})
	t.Run("pre-visit admission fence", func(t *testing.T) {
		h := newAuthTest(t)
		session := h.issueSession(true, "new")
		key := qaDeviceKey(false)
		challenge := h.refreshChallenge(key)
		body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
		h.repo.updateV2BeforeHook = func(context.Context) error { return svc.ErrUnavailable }
		checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
	})
}

func ptrInt(value int) *int { return &value }

// A rotation that may have committed stays unknown even once the challenge
// cutoff has passed: the helper must not be told to keep its predecessor.
func TestV2RefreshUnknownRotationAfterCutoffStaysUnknown(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	challenge := h.refreshChallenge(key)
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
	h.repo.v2CommitFault = "unknown"
	h.repo.afterUnknownCommitHook = func() { h.clock.set(ptrInt(121), ptrInt(121)) }
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 500, "refresh_outcome_unknown", 301)
}
func TestV2RefreshProviderOutageKeepsSpendAndAllowsFreshChallenge(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	first := h.refreshChallenge(qaDeviceKey(false))
	firstBody := refreshWire(h.refreshProof(first, session.RefreshToken, qaDeviceKey(false)), session.RefreshToken)
	h.discord.check = func(context.Context, string) error { return svc.ErrUnavailable }
	checkV2Wire(t, h.request("POST", qaRefresh, firstBody, ""), 503, "refresh_not_committed", 602)
	if h.repo.browser[first.ID].Phase != svc.DiscordTerminal {
		t.Fatal("provider outage reopened the spent challenge")
	}
	spendRows := 0
	for _, row := range h.repo.browserLog {
		if row.Action == "refresh.claim" && row.Outcome == "allow" && row.Reason == "spent" {
			spendRows++
		}
	}
	if spendRows != 1 {
		t.Fatalf("provider outage left %d committed refresh spend rows, want 1", spendRows)
	}
	if a := h.repo.v2[qaAccount]; a.Refresh.Digest != sha256.Sum256(decodedBrowser(t, session.RefreshToken)) {
		t.Fatal("provider outage changed the predecessor")
	}
	h.discord.check = nil
	checkV2Wire(t, h.refresh(session.RefreshToken), 200, "", 0)
}

func TestV2AdminAuditsDenialAndRollsBackResetWithoutAudit(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(true, "new")
	admin := h.issueSession(false, "admin")
	before := h.repo.v2[qaAccount].DeviceEpoch
	checkV2Wire(t, h.interactive(true, "rebind"), 401, "authentication_failed", 301)
	path := qaAdmin + "devices/hwid-reset"
	h.repo.audit.SetUnavailable(true)
	checkV2Wire(t, h.protected("POST", path, qaReason, s.AccessToken), 503, "not_ready", 602)
	h.repo.audit.Flush()
	denials, _ := h.repo.denialJournal.Entries()
	if n := len(denials); n != 1 || denials[0].Action != "admin.devices/hwid-reset" {
		t.Fatal("unavailable audit did not preserve the denied reset")
	}
	checkV2Wire(t, h.protected("POST", path, qaReason, admin.AccessToken), 503, "not_ready", 602)
	h.repo.audit.Flush()
	h.repo.setAuditUnavailable(h.t, false)
	if a := h.repo.v2[qaAccount]; a.Device.HWIDResetPending || a.DeviceEpoch != before {
		t.Fatal("reset escaped failed audit")
	}
	checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 200, "", 0)
	checkV2Wire(t, h.protected("POST", path, qaReason, s.AccessToken), 403, "forbidden", 401)
	checkV2Wire(t, h.protected("POST", path, qaReason, admin.AccessToken), 204, "", 0)
	checkV2Wire(t, h.protected("GET", qaMe, "", s.AccessToken), 401, "unauthenticated", 302)
	checkV2Wire(t, h.refresh(s.RefreshToken), 401, "authentication_failed", 301)
	checkV2Wire(t, h.interactive(true, "wrong-key"), 401, "authentication_failed", 301)
	after := h.issueSession(true, "rebind")
	if s.Device != after.Device || h.repo.v2[qaAccount].DeviceEpoch != before+1 {
		t.Fatal("same-key rebind replaced the registered device identity")
	}
	h.discord.roles[qaOther] = []string{"3"}
	checkV2Wire(t, h.protected("GET", qaAdmin+"devices", "", admin.AccessToken), 403, "forbidden", 401)
	for _, e := range h.repo.browserLog {
		if e.Actor == qaAccount || e.Subject == qaAccount || strings.Contains(e.Reason, "QA support") {
			t.Fatal("audit contains request identity or free-form material")
		}
	}
}

func TestV2ResetRequiresVerifiedSupportDecision(t *testing.T) {
	h := newAuthTest(t)
	h.issueSession(true, "new")
	admin := h.issueSession(false, "admin").AccessToken
	before := h.repo.v2[qaAccount].DeviceEpoch
	path := qaAdmin + "devices/hwid-reset"
	// No verified support decision for the subject.
	h.server.SupportVerifier = &svc.StaticSupportVerifier{Allowed: map[string]bool{}}
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 403, "forbidden", 401)
	if h.repo.v2[qaAccount].DeviceEpoch != before || h.repo.v2[qaAccount].Device.HWIDResetPending {
		t.Fatal("reset proceeded without a verified support decision")
	}
	// A nil verifier fails closed and never resets.
	h.server.SupportVerifier = nil
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 503, "not_ready", 602)
	if h.repo.v2[qaAccount].DeviceEpoch != before {
		t.Fatal("reset proceeded with no support verifier")
	}
	// A verified decision permits the reset and records an opaque reference.
	h.server.SupportVerifier = &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true}}
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 204, "", 0)
	if h.repo.v2[qaAccount].DeviceEpoch != before+1 || !h.repo.v2[qaAccount].Device.HWIDResetPending {
		t.Fatal("verified reset did not advance the binding")
	}
	found := false
	for _, e := range h.repo.browserLog {
		if e.Action == "admin.devices/hwid-reset" && e.Outcome == "allow" {
			if len(e.Decision) != 32 || strings.Trim(e.Decision, "0123456789abcdef") != "" {
				t.Fatal("reset audit did not record an opaque decision reference")
			}
			found = true
		}
	}
	if !found {
		t.Fatal("verified reset was not audited with its decision reference")
	}
}

func TestV2ResetRunsSupportVerificationOutsideRepositorySerialization(t *testing.T) {
	h := newAuthTest(t)
	h.issueSession(true, "new")
	admin := h.issueSession(false, "admin").AccessToken
	verifierEntered := false
	h.server.SupportVerifier = decisionVerifier{
		verify: func(_ context.Context, _ string, generation uint64) (svc.SupportDecision, error) {
			// Provider/ticket verification may block. It must not own the
			// repository serialization lock while doing so.
			if !h.repo.mu.TryLock() {
				return svc.SupportDecision{}, errors.New("support verification ran under repository lock")
			}
			h.repo.mu.Unlock()
			verifierEntered = true
			return svc.SupportDecision{
				Reference: strings.Repeat("a1", 16), Generation: generation,
				ExpiresAt: time.Now().Add(time.Minute),
			}, nil
		},
		consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
	}
	checkV2Wire(t, h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, admin), 204, "", 0)
	if !verifierEntered {
		t.Fatal("support decision verifier was not called")
	}
}

// decisionVerifier is a scripted SupportDecisionVerifier for the reset gate
// tests, giving precise control over empty, expired and reused decisions.
type decisionVerifier struct {
	verify  func(context.Context, string, uint64) (svc.SupportDecision, error)
	consume func(context.Context, svc.SupportDecision, uint64) error
}

func (v decisionVerifier) Verify(ctx context.Context, s string, g uint64) (svc.SupportDecision, error) {
	return v.verify(ctx, s, g)
}
func (v decisionVerifier) Consume(ctx context.Context, d svc.SupportDecision, g uint64) error {
	return v.consume(ctx, d, g)
}

func TestV2ResetRejectsEmptyExpiredAndReusedDecision(t *testing.T) {
	t.Run("empty", func(t *testing.T) {
		h := newAuthTest(t)
		h.issueSession(true, "new")
		admin := h.issueSession(false, "admin").AccessToken
		before := h.repo.v2[qaAccount].DeviceEpoch
		h.server.SupportVerifier = decisionVerifier{
			verify:  func(context.Context, string, uint64) (svc.SupportDecision, error) { return svc.SupportDecision{}, nil },
			consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
		}
		checkV2Wire(t, h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, admin), 403, "forbidden", 401)
		if h.repo.v2[qaAccount].DeviceEpoch != before || h.repo.v2[qaAccount].Device.HWIDResetPending {
			t.Fatal("reset proceeded with an empty decision reference")
		}
	})
	t.Run("empty-reference-valid-expiry", func(t *testing.T) {
		// A nonempty expiry must not mask a missing reference.
		h := newAuthTest(t)
		h.issueSession(true, "new")
		admin := h.issueSession(false, "admin").AccessToken
		before := h.repo.v2[qaAccount].DeviceEpoch
		h.server.SupportVerifier = decisionVerifier{
			verify: func(context.Context, string, uint64) (svc.SupportDecision, error) {
				return svc.SupportDecision{ExpiresAt: time.Now().Add(time.Minute)}, nil
			},
			consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
		}
		checkV2Wire(t, h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, admin), 403, "forbidden", 401)
		if h.repo.v2[qaAccount].DeviceEpoch != before || h.repo.v2[qaAccount].Device.HWIDResetPending {
			t.Fatal("reset proceeded with a missing decision reference")
		}
	})
	t.Run("expired", func(t *testing.T) {
		h := newAuthTest(t)
		h.issueSession(true, "new")
		admin := h.issueSession(false, "admin").AccessToken
		before := h.repo.v2[qaAccount].DeviceEpoch
		h.server.SupportVerifier = decisionVerifier{
			verify: func(context.Context, string, uint64) (svc.SupportDecision, error) {
				return svc.SupportDecision{Reference: strings.Repeat("ab", 16), ExpiresAt: time.Now().Add(-time.Minute)}, nil
			},
			consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
		}
		checkV2Wire(t, h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, admin), 403, "forbidden", 401)
		if h.repo.v2[qaAccount].DeviceEpoch != before || h.repo.v2[qaAccount].Device.HWIDResetPending {
			t.Fatal("reset proceeded with an expired decision")
		}
	})
	t.Run("stale-generation", func(t *testing.T) {
		// A decision bound to an earlier device generation is rejected once the
		// device generation has advanced.
		h := newAuthTest(t)
		h.issueSession(true, "new")
		admin := h.issueSession(false, "admin").AccessToken
		before := h.repo.v2[qaAccount].DeviceEpoch
		v := &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true}}
		stale, err := v.Verify(context.Background(), qaAccount, before-1)
		if err != nil {
			t.Fatal(err)
		}
		h.server.SupportVerifier = decisionVerifier{
			verify:  func(context.Context, string, uint64) (svc.SupportDecision, error) { return stale, nil },
			consume: func(ctx context.Context, d svc.SupportDecision, g uint64) error { return v.Consume(ctx, d, g) },
		}
		checkV2Wire(t, h.protected("POST", qaAdmin+"devices/hwid-reset", qaReason, admin), 403, "forbidden", 401)
		if h.repo.v2[qaAccount].DeviceEpoch != before || h.repo.v2[qaAccount].Device.HWIDResetPending {
			t.Fatal("reset proceeded with a stale-generation decision")
		}
	})
	t.Run("reused", func(t *testing.T) {
		// A reference is single-use: the second consume of the same reference is
		// rejected, so a replayed decision cannot reset again.
		v := &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true}}
		d, err := v.Verify(context.Background(), qaAccount, 1)
		if err != nil {
			t.Fatal(err)
		}
		if err := v.Consume(context.Background(), d, 1); err != nil {
			t.Fatal(err)
		}
		if err := v.Consume(context.Background(), d, 1); !errors.Is(err, svc.ErrForbidden) {
			t.Fatalf("reused decision consumed twice: %v", err)
		}
	})
}

// TestV2ResetRejectsReplayedDecisionAtRoute verifies the route consumes a
// decision reference so a replayed reference cannot reset the device a second
// time, and that a decision bound to the pre-reset generation is rejected.
func TestV2ResetRejectsReplayedDecisionAtRoute(t *testing.T) {
	h := newAuthTest(t)
	h.issueSession(true, "new")
	admin := h.issueSession(false, "admin").AccessToken
	path := qaAdmin + "devices/hwid-reset"
	v := &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true}}
	first, err := v.Verify(context.Background(), qaAccount, h.repo.v2[qaAccount].DeviceEpoch)
	if err != nil {
		t.Fatal(err)
	}
	h.server.SupportVerifier = decisionVerifier{
		verify:  func(context.Context, string, uint64) (svc.SupportDecision, error) { return first, nil },
		consume: func(ctx context.Context, d svc.SupportDecision, g uint64) error { return v.Consume(ctx, d, g) },
	}
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 204, "", 0)
	if !h.repo.v2[qaAccount].Device.HWIDResetPending {
		t.Fatal("first reset did not clear the binding")
	}
	if !h.repo.v2SupportDecisions[first.Reference] {
		t.Fatal("successful reset did not consume its verified support decision")
	}
	// The device generation advanced and the reference is single-use: the same
	// reference must now be rejected.
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 403, "forbidden", 401)
}

func TestV2ResetDecisionCanRetryAfterTransactionRollback(t *testing.T) {
	h := newAuthTest(t)
	h.issueSession(true, "new")
	admin := h.issueSession(false, "admin").AccessToken
	path := qaAdmin + "devices/hwid-reset"
	v := &svc.StaticSupportVerifier{Allowed: map[string]bool{qaAccount: true}}
	decision, err := v.Verify(context.Background(), qaAccount, h.repo.v2[qaAccount].DeviceEpoch)
	if err != nil {
		t.Fatal(err)
	}
	h.server.SupportVerifier = decisionVerifier{
		verify:  func(context.Context, string, uint64) (svc.SupportDecision, error) { return decision, nil },
		consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
	}
	h.repo.audit.SetUnavailable(true)
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 503, "not_ready", 602)
	h.repo.audit.Flush()
	if h.repo.v2SupportDecisions[decision.Reference] {
		t.Fatal("rolled-back reset consumed the support decision")
	}
	h.repo.setAuditUnavailable(t, false)
	checkV2Wire(t, h.protected("POST", path, qaReason, admin), 204, "", 0)
	if !h.repo.v2SupportDecisions[decision.Reference] {
		t.Fatal("committed reset did not consume the support decision")
	}
}

func TestLegacyResetRejectsMissingAndStaleSupportDecision(t *testing.T) {
	f := setup(t)
	f.provider.roles["discord-user-1"] = []string{"admin-role"}
	admin := f.login(t, true)
	account, err := f.repository.AccountByDiscord(context.Background(), admin.Account)
	if err != nil {
		t.Fatal(err)
	}
	verifier := decisionVerifier{
		verify: func(context.Context, string, uint64) (svc.SupportDecision, error) {
			return svc.SupportDecision{ExpiresAt: time.Now().Add(time.Minute), Generation: uint64(account.Epoch)}, nil
		},
		consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
	}
	service := &svc.AdminService{Identity: f.identity, Repo: f.repository, SupportVerifier: verifier}
	if err := service.ResetDeviceHWID(context.Background(), admin.AccessToken, admin.Account, "approved support request"); !errors.Is(err, svc.ErrForbidden) {
		t.Fatalf("legacy reset accepted missing decision reference: %v", err)
	}
	verifier.verify = func(context.Context, string, uint64) (svc.SupportDecision, error) {
		return svc.SupportDecision{Reference: strings.Repeat("cd", 16), ExpiresAt: time.Now().Add(time.Minute), Generation: uint64(account.Epoch) - 1}, nil
	}
	service.SupportVerifier = verifier
	if err := service.ResetDeviceHWID(context.Background(), admin.AccessToken, admin.Account, "approved support request"); !errors.Is(err, svc.ErrForbidden) {
		t.Fatalf("legacy reset accepted stale-generation decision: %v", err)
	}
	current, err := f.repository.AccountByDiscord(context.Background(), admin.Account)
	if err != nil || current.Epoch != account.Epoch {
		t.Fatalf("rejected reset changed account epoch: %d err=%v", current.Epoch, err)
	}
}

func TestLegacyResetRevalidatesAdminSessionInWriteTransaction(t *testing.T) {
	f := setup(t)
	f.provider.roles["discord-user-1"] = []string{"admin-role"}
	admin := f.login(t, true)
	account, err := f.repository.AccountByDiscord(context.Background(), admin.Account)
	if err != nil {
		t.Fatal(err)
	}
	f.repository.beforeReset = func() {
		raw, decodeErr := base64.RawURLEncoding.Strict().DecodeString(admin.AccessToken)
		if decodeErr != nil {
			t.Fatal(decodeErr)
		}
		digest := sha256.Sum256(raw)
		if revokeErr := f.repository.RevokeSession(context.Background(), digest[:]); revokeErr != nil {
			t.Fatal(revokeErr)
		}
	}
	service := &svc.AdminService{Identity: f.identity, Repo: f.repository, SupportVerifier: decisionVerifier{
		verify: func(context.Context, string, uint64) (svc.SupportDecision, error) {
			return svc.SupportDecision{Reference: strings.Repeat("ef", 16), Generation: uint64(account.Epoch), ExpiresAt: time.Now().Add(time.Minute)}, nil
		},
		consume: func(context.Context, svc.SupportDecision, uint64) error { return nil },
	}}
	if err = service.ResetDeviceHWID(context.Background(), admin.AccessToken, admin.Account, "approved support request"); !errors.Is(err, svc.ErrUnauth) {
		t.Fatalf("reset accepted revoked admin session at transaction boundary: %v", err)
	}
	current, err := f.repository.AccountByDiscord(context.Background(), admin.Account)
	if err != nil || current.Epoch != account.Epoch {
		t.Fatalf("revoked actor reset changed subject generation: epoch=%d err=%v", current.Epoch, err)
	}
}

func TestV2CredentialNamespacesAreIsolated(t *testing.T) {
	h := newAuthTest(t)
	s := h.issueSession(false, "new")
	f := setup(t)
	legacy := f.login(t, false)
	h.server.Identity = f.identity
	for _, path := range []string{qaMe, "/v1/releases/metadata/timestamp.json"} {
		checkV2Wire(t, h.protected("GET", path, "", legacy.AccessToken), 401, "unauthenticated", 302)
	}
	for _, route := range []struct{ method, path string }{{"GET", "/v1/me"}, {"POST", "/v1/sessions"}, {"DELETE", "/v1/sessions/current"}, {"GET", "/v2/startup/check/dev"}} {
		checkV2Wire(t, h.protected(route.method, route.path, "", s.AccessToken), 404, "not_found", 603)
	}
	r, w := h.req("GET", "/v1/me", "", "", v2Authorization(s.AccessToken))
	h.server.FixtureHandler().ServeHTTP(w, r)
	checkV2Wire(t, w, http.StatusUnauthorized, "unauthenticated", 302)
}

func TestV2CurrentSessionRevocationKeepsUnrelatedAccessAndRefresh(t *testing.T) {
	h := newAuthTest(t)
	first := h.issueSession(false, "new")
	second := h.issueSession(false, "new")
	current := h.issueSession(true, "new")
	checkV2Wire(t, h.protected("DELETE", qaCurrent, "", current.AccessToken), 204, "", 0)
	checkV2Wire(t, h.protected("GET", qaMe, "", current.AccessToken), 401, "unauthenticated", 302)
	checkV2Wire(t, h.protected("GET", qaMe, "", first.AccessToken), 200, "", 0)
	checkV2Wire(t, h.protected("GET", qaMe, "", second.AccessToken), 200, "", 0)
	checkV2Wire(t, h.refresh(current.RefreshToken), 200, "", 0)
}

// A clock that steps backwards while rotation waits for the repository rolls
// back; neither cutoff elapsed, so the helper must keep its predecessor.
func TestV2RefreshClockRegressionDuringRotationIsNotExpiry(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	h.clock.set(ptrInt(5), ptrInt(5))
	challenge := h.refreshChallenge(key)
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
	h.repo.updateV2BeforeHook = func(context.Context) error {
		h.clock.set(ptrInt(1), ptrInt(5))
		return nil
	}
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
}

// A clock fence detected inside the rotation visit is not expiry: neither
// cutoff elapsed, nothing may commit and the helper keeps its predecessor.
func TestV2RefreshClockFenceInsideRotationIsNotExpiry(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	h.clock.set(ptrInt(5), ptrInt(5))
	challenge := h.refreshChallenge(key)
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
	inRotation := false
	h.discord.check = func(context.Context, string) error {
		inRotation = true
		return nil
	}
	h.repo.predecessorHook = func() {
		if inRotation {
			h.clock.set(ptrInt(1), ptrInt(5))
		}
	}
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
}

// A challenge that expires while the provider-denial audit waits for the
// repository is expiry, not a retryable refusal.
func TestV2RefreshExpiryDuringProviderDenialAuditIsAuthentication(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	challenge := h.refreshChallenge(key)
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
	h.discord.check = func(context.Context, string) error {
		h.repo.updateV2BeforeHook = func(context.Context) error {
			h.clock.set(ptrInt(121), ptrInt(121))
			return svc.ErrV2NotCommitted
		}
		return svc.ErrUnauth
	}
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 401, "authentication_failed", 301)
}

// A visit that stages only a denial row cannot have rotated or retired
// anything, so an uncertain commit of it is still "not committed".
func TestV2RefreshUnknownDenialOnlyCommitIsNotCommitted(t *testing.T) {
	h := newAuthTest(t)
	session := h.issueSession(true, "new")
	key := qaDeviceKey(false)
	challenge := h.refreshChallenge(key)
	body := refreshWire(h.refreshProof(challenge, session.RefreshToken, key), session.RefreshToken)
	h.discord.check = func(context.Context, string) error {
		// The predecessor stops being live between the spend and the rotation.
		for id, account := range h.repo.v2 {
			account.Refresh.ExpiresAt = account.Refresh.IssuedAt
			h.repo.v2[id] = account
		}
		h.repo.v2CommitFault = "unknown-denial"
		return nil
	}
	checkV2Wire(t, h.request("POST", qaRefresh, body, ""), 503, "refresh_not_committed", 602)
}
