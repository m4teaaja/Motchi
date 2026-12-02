package slice_test

import (
	"context"
	"crypto/hmac"
	"errors"
	"sync"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// qaRepo is the in-memory V2 repository acknowledged by the service's explicit
// DiscordRepository composition (the QA opt-in). It implements only the V2
// interactive transaction boundary; the legacy Repository is absent from the V2
// composition and is never exercised by the public V2 handler.
type qaRepo struct {
	mu         sync.Mutex
	browser    map[string]svc.DiscordClaim
	browserLog []svc.DiscordAudit
	audit      *svc.MemoryAudit

	v2             map[string]svc.V2Account
	v2Access       map[[32]byte]v2History
	v2Refresh      map[[32]byte]v2History
	v2Floor        time.Time
	v2Unreconciled bool
}

type v2History struct {
	account string
	until   time.Time
}

func newQARepo() *qaRepo {
	journal := svc.NewMemoryDenialJournal(4096)
	return &qaRepo{
		audit:     svc.NewMemoryAudit(4096, journal),
		v2:        make(map[string]svc.V2Account),
		v2Access:  make(map[[32]byte]v2History),
		v2Refresh: make(map[[32]byte]v2History),
	}
}

func (r *qaRepo) CreateDiscord(ctx context.Context, c svc.DiscordClaim, utc time.Time, mono time.Duration) error {
	r.mu.Lock()
	defer r.mu.Unlock()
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

func (r *qaRepo) InvalidateDiscord(ctx context.Context, epoch string) error {
	r.mu.Lock()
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

func (r *qaRepo) UpdateDiscord(ctx context.Context, s svc.DiscordSelector, update func(*svc.DiscordClaim, svc.DiscordTransaction) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	var selected *svc.DiscordClaim
	for _, c := range r.browser {
		if s.ID != "" && c.ID == s.ID || s.State != "" && c.State == s.State ||
			c.Operation == "discord" && (s.Browser != ([32]byte{}) && hmac.Equal(c.Browser[:], s.Browser[:]) || s.Start != ([32]byte{}) && hmac.Equal(c.Start[:], s.Start[:])) {
			selected = &c
			break
		}
	}
	tx := r.beginV2()
	if err := update(selected, tx); err != nil {
		return tx.rollback(err)
	}
	return tx.finish(ctx, func() {
		if selected != nil {
			r.browser[selected.ID] = *selected
		}
	})
}

func (r *qaRepo) UpdateV2(ctx context.Context, apply func(svc.V2Transaction) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if ctx.Err() != nil {
		return svc.ErrV2NotCommitted
	}
	tx := r.beginV2()
	if err := apply(tx); err != nil {
		return errors.Join(svc.ErrV2NotCommitted, tx.rollback(err))
	}
	if err := tx.finish(ctx, func() {}); err != nil {
		return errors.Join(svc.ErrV2NotCommitted, err)
	}
	return nil
}

func (r *qaRepo) GuardV2(ctx context.Context, digest [32]byte, commit func(*svc.V2Account, time.Time) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if ctx.Err() != nil || r.v2Unreconciled || r.audit.AdmissionClosed() {
		return svc.ErrUnavailable
	}
	a, _ := r.beginV2().Access(digest)
	return commit(a, r.v2Floor)
}

type qaTx struct {
	repo     *qaRepo
	accounts map[string]*svc.V2Account
	audit    []svc.DiscordAudit
	floor    time.Time
	check    func() error
}

func (r *qaRepo) beginV2() *qaTx {
	return &qaTx{repo: r, accounts: make(map[string]*svc.V2Account), floor: r.v2Floor}
}

func (tx *qaTx) Access(digest [32]byte) (*svc.V2Account, error) {
	for id, a := range tx.repo.v2 {
		for _, token := range a.Access {
			if token.Digest == digest && !token.IssuedAt.IsZero() {
				return tx.Account(id, false)
			}
		}
	}
	return tx.retired(digest, tx.repo.v2Access)
}

func (tx *qaTx) Predecessor(digest [32]byte) (*svc.V2Account, error) {
	for id, a := range tx.repo.v2 {
		if a.Refresh.Digest == digest && !a.Refresh.IssuedAt.IsZero() {
			return tx.Account(id, false)
		}
	}
	return tx.retired(digest, tx.repo.v2Refresh)
}

func (tx *qaTx) retired(digest [32]byte, history map[[32]byte]v2History) (*svc.V2Account, error) {
	if retired := history[digest]; retired.until.After(tx.floor) {
		return tx.Account(retired.account, false)
	}
	return nil, nil
}

func (tx *qaTx) Account(id string, create bool) (*svc.V2Account, error) {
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

func (tx *qaTx) AcceptTime(now svc.V2Time) error {
	if tx.repo.v2Unreconciled || tx.repo.audit.AdmissionClosed() || now.Lower.Before(tx.floor) {
		return svc.ErrUnavailable
	}
	tx.floor = now.Lower
	return nil
}

func (tx *qaTx) BeforeCommit(check func() error) { tx.check = check }

func (tx *qaTx) Audit(e svc.DiscordAudit) error {
	tx.audit = append(tx.audit, e)
	return nil
}

func (tx *qaTx) rollback(cause error) error {
	if len(tx.audit) != 0 {
		return errors.Join(cause, tx.repo.audit.PreserveDenials(tx.audit))
	}
	return cause
}

func (tx *qaTx) finish(ctx context.Context, publishClaim func()) error {
	if ctx.Err() != nil {
		return tx.rollback(svc.ErrUnavailable)
	}
	if tx.check != nil {
		if err := tx.check(); err != nil {
			return tx.rollback(err)
		}
	}
	r := tx.repo
	publish := func() {
		r.v2Floor = tx.floor
		for id, a := range tx.accounts {
			old := r.v2[id]
			for i, token := range old.Access {
				if token.Digest != a.Access[i].Digest && !token.IssuedAt.IsZero() {
					r.rememberRetired(id, r.v2Access, token)
				}
			}
			if old.Refresh.Digest != a.Refresh.Digest && !old.Refresh.IssuedAt.IsZero() {
				r.rememberRetired(id, r.v2Refresh, old.Refresh.V2Token)
			}
			r.v2[id] = *a
		}
		r.browserLog = append(r.browserLog, tx.audit...)
		publishClaim()
	}
	if len(tx.audit) == 0 {
		publish()
		return nil
	}
	return r.audit.Commit(ctx, tx.audit, publish, nil)
}

func (r *qaRepo) rememberRetired(id string, history map[[32]byte]v2History, token svc.V2Token) {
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

func (*qaTx) ConsumeSupportDecision(string, string, uint64, time.Time, time.Time) error {
	return svc.ErrForbidden
}
