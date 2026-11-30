package service_test

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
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
		if old.ID == c.ID || old.State == c.State || old.Start == c.Start {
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
			s.Browser != ([32]byte{}) && hmac.Equal(c.Browser[:], s.Browser[:]) || s.Start != ([32]byte{}) && hmac.Equal(c.Start[:], s.Start[:]) {
			selected = &c
			break
		}
	}
	tx := &browserTx{repo: r, claim: selected}
	if err := update(selected, tx); err != nil {
		return err
	}
	if ctx.Err() != nil {
		return svc.ErrUnavailable
	}
	if tx.live != nil && !tx.live() {
		return svc.ErrUnauth
	}
	if tx.commit != nil {
		tx.commit()
	}
	if selected != nil {
		r.browser[selected.ID] = *selected
	}
	r.browserLog = append(r.browserLog, tx.audit...)
	return nil
}

type browserTx struct {
	repo   *repo
	claim  *svc.DiscordClaim
	audit  []svc.DiscordAudit
	commit func()
	live   func() bool
}

func (tx *browserTx) Audit(e svc.DiscordAudit) error {
	if tx.repo.auditDown || len(tx.repo.browserLog)+len(tx.audit) >= 4096 {
		return svc.ErrUnavailable
	}
	tx.audit = append(tx.audit, e)
	return nil
}

func (tx *browserTx) Issue(in svc.DiscordIssuance, audit svc.DiscordAudit) (string, error) {
	r := tx.repo
	id := tx.claim.Identity.UserID
	a := r.accounts[id]
	if a.Disabled || tx.claim.Phase != svc.DiscordIssuing || !in.Live() {
		return "", svc.ErrUnauth
	}
	if a.ID == "" {
		a = svc.Account{ID: id, DiscordID: id, Epoch: 1}
	}
	d, exists := r.devices[id]
	mutation := ""
	if !exists {
		digest := sha256.Sum256(in.PublicKey[:])
		d = svc.Device{ID: hex.EncodeToString(digest[:16]), AccountID: id, PublicKey: in.PublicKey[:], HWIDSignal: in.HWIDDigest, RegisteredAt: in.At}
		mutation = "discord.device_registered"
	} else if d.Revoked || !hmac.Equal(d.PublicKey, in.PublicKey[:]) {
		return "", svc.ErrUnauth
	} else if d.HWIDResetPending {
		d.HWIDSignal, d.HWIDResetPending = in.HWIDDigest, false
		mutation = "discord.device_rebound"
	} else if !hmac.Equal([]byte(d.HWIDSignal), []byte(in.HWIDDigest)) {
		return "", svc.ErrUnauth
	}
	active := 0
	for _, s := range r.sessions {
		if s.AccountID == id && !s.Revoked && s.ExpiresAt.After(in.At) {
			active++
		}
	}
	if active >= in.Cap {
		return "", svc.ErrCapacity
	}
	if mutation != "" {
		event := audit
		event.Action = mutation
		if err := tx.Audit(event); err != nil {
			return "", err
		}
	}
	if err := tx.Audit(audit); err != nil {
		return "", err
	}
	tx.live = in.Live
	tx.commit = func() {
		r.accounts[id], r.devices[id] = a, d
		for key, prior := range r.refresh {
			if prior.AccountID == id && !prior.Revoked {
				prior.Revoked = true
				r.refresh[key] = prior
			}
		}
		r.sessions[string(in.AccessDigest[:])] = svc.Session{Digest: in.AccessDigest[:], AccountID: id, DeviceID: d.ID, Epoch: a.Epoch, ExpiresAt: in.AccessUntil}
		if in.Remember {
			r.refresh[string(in.RefreshDigest[:])] = svc.Refresh{Digest: in.RefreshDigest[:], AccountID: id, DeviceID: d.ID, ExpiresAt: in.RefreshUntil, Generation: 1}
		}
	}
	return d.ID, nil
}
