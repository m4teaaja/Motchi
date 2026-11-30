package service_test

import (
	"context"
	"crypto/hmac"
	"errors"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// The fixture uses the existing identity mutex for claims, audit, revocation,
// and issuance. Its staged writes model rollback, with process-local evidence.
func (r *repo) CreateDiscord(ctx context.Context, c svc.DiscordClaim, utc time.Time, mono time.Duration) error {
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

func (r *repo) InvalidateDiscord(ctx context.Context, epoch string) error {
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

func (r *repo) UpdateDiscord(ctx context.Context, s svc.DiscordSelector, update func(*svc.DiscordClaim, svc.DiscordTransaction) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.browserFault != nil {
		return r.browserFault
	}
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
		return err
	}
	if err := tx.finish(ctx); err != nil {
		return err
	}
	if selected != nil {
		prior := r.browser[selected.ID]
		r.browser[selected.ID] = *selected
		if selected.Operation == "refresh" && selected.Phase == svc.DiscordTerminal && prior.Phase != svc.DiscordTerminal && r.v2Spent != nil {
			r.v2Spent <- selected.ID
		}
	}
	return nil
}

type v2History struct {
	account string
	until   time.Time
}

type browserTx struct {
	repo     *repo
	accounts map[string]*svc.V2Account
	audit    []svc.DiscordAudit
	floor    time.Time
	check    func() error
}

func (r *repo) beginV2() *browserTx {
	return &browserTx{repo: r, accounts: make(map[string]*svc.V2Account), floor: r.v2Floor}
}

func (r *repo) UpdateV2(ctx context.Context, apply func(svc.V2Transaction) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if ctx.Err() != nil {
		return svc.ErrV2NotCommitted
	}
	tx := r.beginV2()
	if err := apply(tx); err != nil {
		return errors.Join(svc.ErrV2NotCommitted, err)
	}
	for _, e := range tx.audit {
		if e.Action == "refresh.rotate" && e.Outcome == "allow" || e.Action == "refresh.retire" {
			switch r.v2CommitFault {
			case "rollback":
				return svc.ErrV2NotCommitted
			case "unknown":
				if err := tx.finish(ctx); err != nil {
					return errors.Join(svc.ErrV2NotCommitted, err)
				}
				return svc.ErrUnavailable
			}
		}
	}
	if err := tx.finish(ctx); err != nil {
		return errors.Join(svc.ErrV2NotCommitted, err)
	}
	return nil
}

func (r *repo) GuardV2(ctx context.Context, digest [32]byte, commit func(*svc.V2Account, time.Time) error) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if ctx.Err() != nil || r.v2Unreconciled {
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

func (tx *browserTx) AcceptTime(now svc.V2Time) error {
	if tx.repo.v2Unreconciled || now.Lower.Before(tx.floor) {
		return svc.ErrUnavailable
	}
	tx.floor = now.Lower
	return nil
}

func (tx *browserTx) BeforeCommit(check func() error) { tx.check = check }

func (tx *browserTx) Audit(e svc.DiscordAudit) error {
	r := tx.repo
	if r.auditDown || len(r.browserLog)+len(tx.audit) >= 4096 {
		if e.Outcome == "deny" && len(r.v2Denials) < 4096 {
			r.v2Denials = append(r.v2Denials, e)
		}
		return svc.ErrUnavailable
	}
	tx.audit = append(tx.audit, e)
	return nil
}

func (tx *browserTx) finish(ctx context.Context) error {
	r := tx.repo
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	if tx.check != nil {
		if err := tx.check(); err != nil {
			return err
		}
	}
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
	r.browserLog = append(r.browserLog, tx.audit...)
	return nil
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
