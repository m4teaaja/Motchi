package service_test

import (
	"context"
	"crypto/hmac"
	"errors"
	"reflect"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// The fixture uses the existing identity mutex for claims, audit, revocation,
// and issuance. Its staged writes model rollback, with process-local evidence.
func (r *repo) CreateDiscord(ctx context.Context, c svc.DiscordClaim, utc time.Time, mono time.Duration) error {
	if !r.mu.LockCtx(ctx) {
		return svc.ErrUnavailable
	}
	locked := true
	defer func() {
		if locked {
			r.mu.Unlock()
		}
	}()
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	if r.browser == nil {
		r.browser = make(map[string]svc.DiscordClaim)
	}
	for id, old := range r.browser {
		if old.Epoch != c.Epoch || !old.ExpiresAt.After(utc) || old.MonoUntil <= mono {
			delete(r.browser, id)
			continue
		}
		if old.ID == c.ID || old.State == c.State || old.Operation == "discord" && c.Operation == "discord" && old.Start == c.Start {
			return svc.ErrUnauth
		}
	}
	if len(r.browser) >= 512 {
		return svc.ErrUnavailable
	}
	r.browser[c.ID] = c
	return nil
}

func (r *repo) InvalidateDiscord(ctx context.Context, epoch string) error {
	if !r.mu.LockCtx(ctx) {
		return svc.ErrUnavailable
	}
	defer r.mu.Unlock()
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	for id, c := range r.browser {
		if c.Epoch == epoch {
			c.Terminate()
			r.browser[id] = c
		}
	}
	return nil
}

func (r *repo) UpdateDiscord(ctx context.Context, s svc.DiscordSelector, update func(*svc.DiscordClaim, svc.DiscordTransaction) error) error {
	if !r.mu.LockCtx(ctx) {
		return svc.ErrUnavailable
	}
	locked := true
	defer func() {
		if locked {
			r.mu.Unlock()
		}
	}()
	if r.updateDiscordHook != nil {
		r.updateDiscordHook()
	}
	if r.browserFault != nil {
		return r.browserFault
	}
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	var selected *svc.DiscordClaim
	var prior svc.DiscordClaim
	for _, c := range r.browser {
		if s.ID != "" && c.ID == s.ID || s.State != "" && c.State == s.State ||
			c.Operation == "discord" && (s.Browser != ([32]byte{}) && hmac.Equal(c.Browser[:], s.Browser[:]) || s.Start != ([32]byte{}) && hmac.Equal(c.Start[:], s.Start[:])) {
			selected = &c
			prior = c
			break
		}
	}
	tx := r.beginV2()
	if err := update(selected, tx); err != nil {
		r.mu.Unlock()
		locked = false
		return tx.rollback(ctx, err)
	}
	if r.requireDiscordAudit && selected != nil && !reflect.DeepEqual(*selected, prior) && len(tx.audit) == 0 {
		r.mu.Unlock()
		locked = false
		return tx.rollback(ctx, svc.ErrUnavailable)
	}
	err := tx.finish(ctx, func() {
		if selected != nil {
			prior := r.browser[selected.ID]
			r.browser[selected.ID] = *selected
			if selected.Operation == "refresh" && selected.Phase == svc.DiscordTerminal && prior.Phase != svc.DiscordTerminal && r.v2Spent != nil {
				r.v2Spent <- selected.ID
			}
		}
	}, func() {
		if locked {
			r.mu.Unlock()
			locked = false
		}
	})
	if r.updateDiscordAfterHook != nil {
		r.updateDiscordAfterHook()
	}
	return err
}

type v2History struct {
	account string
	until   time.Time
}

type browserTx struct {
	repo      *repo
	accounts  map[string]*svc.V2Account
	audit     []svc.DiscordAudit
	floor     time.Time
	check     func() error
	decisions map[string]bool
}

func (r *repo) beginV2() *browserTx {
	return &browserTx{repo: r, accounts: make(map[string]*svc.V2Account), floor: r.v2Floor, decisions: make(map[string]bool)}
}

func (r *repo) UpdateV2(ctx context.Context, apply func(svc.V2Transaction) error) error {
	if r.updateV2BeforeHook != nil {
		if err := r.updateV2BeforeHook(ctx); err != nil {
			return err
		}
	}
	if !r.mu.LockCtx(ctx) {
		return svc.ErrV2NotCommitted
	}
	locked := true
	defer func() {
		if locked {
			r.mu.Unlock()
		}
	}()
	if ctx.Err() != nil {
		return svc.ErrV2NotCommitted
	}
	tx := r.beginV2()
	if err := apply(tx); err != nil {
		r.mu.Unlock()
		locked = false
		return errors.Join(svc.ErrV2NotCommitted, tx.rollback(ctx, err))
	}
	for _, e := range tx.audit {
		if r.v2CommitFault == "unknown-denial" && e.Action == "refresh.rotate" && e.Outcome == "deny" {
			if err := tx.finish(ctx, func() {}, func() {
				r.mu.Unlock()
				locked = false
			}); err != nil {
				return errors.Join(svc.ErrV2NotCommitted, err)
			}
			return svc.ErrUnavailable
		}
		if e.Action == "refresh.rotate" && e.Outcome == "allow" || e.Action == "refresh.retire" {
			switch r.v2CommitFault {
			case "rollback":
				r.mu.Unlock()
				locked = false
				return tx.rollback(ctx, svc.ErrV2NotCommitted)
			case "unknown":
				if err := tx.finish(ctx, func() {}, func() {
					r.mu.Unlock()
					locked = false
				}); err != nil {
					return errors.Join(svc.ErrV2NotCommitted, err)
				}
				if r.afterUnknownCommitHook != nil {
					r.afterUnknownCommitHook()
				}
				return svc.ErrUnavailable
			}
		}
	}
	if err := tx.finish(ctx, func() {}, func() {
		r.mu.Unlock()
		locked = false
	}); err != nil {
		return errors.Join(svc.ErrV2NotCommitted, err)
	}
	return nil
}

func (r *repo) GuardV2(ctx context.Context, digest [32]byte, commit func(*svc.V2Account, time.Time) error) error {
	if r.beforeV2Guard != nil {
		r.beforeV2Guard()
	}
	if !r.mu.LockCtx(ctx) {
		return svc.ErrUnavailable
	}
	defer r.mu.Unlock()
	if ctx.Err() != nil || r.v2Unreconciled || r.audit.AdmissionClosed() {
		return svc.ErrUnavailable
	}
	a, _ := r.beginV2().Access(digest)
	return commit(a, r.v2Floor)
}

func (tx *browserTx) Access(digest [32]byte) (*svc.V2Account, error) {
	for id, a := range tx.repo.v2 {
		for _, token := range a.Access {
			if token.Digest == digest && !token.IssuedAt.IsZero() {
				return tx.Account(id, false)
			}
		}
	}
	return tx.retired(digest, tx.repo.v2AccessHistory)
}

func (tx *browserTx) Predecessor(digest [32]byte) (*svc.V2Account, error) {
	if tx.repo.predecessorHook != nil {
		tx.repo.predecessorHook()
	}
	for id, a := range tx.repo.v2 {
		if a.Refresh.Digest == digest && !a.Refresh.IssuedAt.IsZero() {
			return tx.Account(id, false)
		}
	}
	return tx.retired(digest, tx.repo.v2RefreshHistory)
}

func (tx *browserTx) retired(digest [32]byte, history map[[32]byte]v2History) (*svc.V2Account, error) {
	if retired := history[digest]; retired.until.After(tx.floor) {
		return tx.Account(retired.account, false)
	}
	return nil, nil
}

func (tx *browserTx) Account(id string, create bool) (*svc.V2Account, error) {
	if a := tx.accounts[id]; a != nil {
		return a, nil
	}
	a, ok := tx.repo.v2[id]
	if !ok && !create {
		return nil, nil
	}
	if !ok {
		a = svc.V2Account{DiscordID: id, AccountEpoch: 1, DeviceEpoch: 1}
	}
	a.Device.PublicKey = append([]byte(nil), a.Device.PublicKey...)
	tx.accounts[id] = &a
	return &a, nil
}

func (tx *browserTx) ConsumeSupportDecision(reference, subject string, generation uint64, expiresAt, now time.Time) error {
	if len(reference) != 32 || subject == "" || expiresAt.IsZero() || !expiresAt.After(now) || tx.repo.v2SupportDecisions[reference] || tx.decisions[reference] {
		return svc.ErrForbidden
	}
	account := tx.accounts[subject]
	if account == nil {
		return svc.ErrForbidden
	}
	if account.DeviceEpoch != generation {
		return svc.ErrForbidden
	}
	tx.decisions[reference] = true
	return nil
}

func (tx *browserTx) AcceptTime(now svc.V2Time) error {
	if tx.repo.v2Unreconciled || tx.repo.audit.AdmissionClosed() || now.Lower.Before(tx.floor) {
		return svc.ErrUnavailable
	}
	tx.floor = now.Lower
	return nil
}

func (tx *browserTx) BeforeCommit(check func() error) { tx.check = check }

func (tx *browserTx) Audit(e svc.DiscordAudit) error {
	tx.audit = append(tx.audit, e)
	return nil
}

func (tx *browserTx) rollback(ctx context.Context, cause error) error {
	if len(tx.audit) != 0 {
		return errors.Join(cause, tx.repo.audit.PreserveDenialsContext(ctx, tx.audit))
	}
	return cause
}

func (tx *browserTx) finish(ctx context.Context, publishClaim, releaseSerialization func()) error {
	if ctx.Err() != nil {
		releaseSerialization()
		return tx.rollback(ctx, svc.ErrUnavailable)
	}
	if tx.check != nil {
		if err := tx.check(); err != nil {
			releaseSerialization()
			return tx.rollback(ctx, err)
		}
	}
	r := tx.repo
	publish := func() {
		r.v2Floor = tx.floor
		for id, a := range tx.accounts {
			old := r.v2[id]
			for i, token := range old.Access {
				if token.Digest != a.Access[i].Digest && !token.IssuedAt.IsZero() {
					r.rememberRetired(id, r.v2AccessHistory, token)
				}
			}
			if old.Refresh.Digest != a.Refresh.Digest && !old.Refresh.IssuedAt.IsZero() {
				r.rememberRetired(id, r.v2RefreshHistory, old.Refresh.V2Token)
			}
			r.v2[id] = *a
		}
		for reference := range tx.decisions {
			r.v2SupportDecisions[reference] = true
		}
		r.browserLog = append(r.browserLog, tx.audit...)
		publishClaim()
	}
	if len(tx.audit) == 0 {
		publish()
		return nil
	}
	for _, e := range tx.audit {
		if r.refuseAuditAction != "" && e.Action == r.refuseAuditAction {
			// Test-only seam: refuse this one commit as a down journal would.
			r.audit.SetUnavailable(true)
			defer r.audit.SetUnavailable(false)
			break
		}
	}
	return r.audit.Commit(ctx, tx.audit, publish, releaseSerialization)
}
func (r *repo) rememberRetired(id string, history map[[32]byte]v2History, token svc.V2Token) {
	if len(history) >= 4096 {
		for digest, old := range history {
			if !old.until.After(r.v2Floor) {
				delete(history, digest)
			}
		}
	}
	if len(history) < 4096 {
		history[token.Digest] = v2History{account: id, until: token.ExpiresAt.Add(time.Hour)}
	}
}

func (r *repo) setAuditUnavailable(t *testing.T, down bool) {
	t.Helper()
	r.audit.SetUnavailable(down)
	if !down {
		// Independent checkpoint storage is simulated by the test fixture.
		im := r.audit.Image()
		if err := r.audit.Restore(im, im.Checkpoint()); err != nil {
			t.Fatal(err)
		}
	}
}
