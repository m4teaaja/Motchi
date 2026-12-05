package service

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"time"
)

type v2Credentials struct {
	access, refresh []byte
}

func newV2Credentials(remember bool) (v2Credentials, error) {
	access, err := randomToken()
	if err != nil || !remember {
		return v2Credentials{access: access}, err
	}
	refresh, err := randomToken()
	return v2Credentials{access: access, refresh: refresh}, err
}

func (c v2Credentials) result(a *V2Account, access V2Token, g v2Grant) AuthResult {
	return AuthResult{AccessToken: base64.RawURLEncoding.EncodeToString(c.access),
		RefreshToken: base64.RawURLEncoding.EncodeToString(c.refresh), Account: a.DiscordID,
		Device: a.Device.ID, Entitlements: g.channels(), ExpiresAt: access.ExpiresAt}
}

func (c v2Credentials) putAccess(slot *V2Token, now V2Time, a *V2Account) {
	*slot = newV2Token(sha256.Sum256(c.access), now, a, v2AccessLifetime)
}

func (f *DiscordV2) issue(ctx context.Context, work DiscordClaim, key []byte, hwid string, remember bool) (AuthResult, error) {
	if f.remaining(&work) <= 0 || ctx.Err() != nil {
		return AuthResult{}, f.claimFailure(ctx, work.ID, ErrUnavailable)
	}
	g, err := f.membership(ctx, work.Identity.UserID)
	if err != nil {
		if providerOutage(err) && ctx.Err() == nil {
			return AuthResult{}, f.providerUnavailable(ctx, work.ID, DiscordIssuing)
		}
		return AuthResult{}, f.claimFailure(ctx, work.ID, err)
	}
	// Membership can complete after either claim cutoff. Commit the audited
	// liveness cleanup before generating credentials or entering issuance.
	if f.remaining(&work) <= 0 {
		return AuthResult{}, f.claimFailure(ctx, work.ID, ErrUnauth)
	}
	credentials, err := newV2Credentials(remember)
	if err != nil {
		return AuthResult{}, ErrUnavailable
	}
	defer clear(credentials.access)
	defer clear(credentials.refresh)
	deviceID, err := randomToken()
	if err != nil {
		return AuthResult{}, ErrUnavailable
	}
	var out AuthResult
	outcome := ErrUnauth
	err = f.store.UpdateDiscord(ctx, DiscordSelector{ID: work.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if c == nil || c.Phase != DiscordIssuing || c.Identity != work.Identity {
			return nil
		}
		// A cutoff crossed since membership is audited here: the durable
		// repository rejects an expiry mutation without its row.
		if cause := f.livenessCause(c); cause != "" {
			if err := tx.Audit(f.audit(ctx, c, "discord.cleanup", "deny", cause)); err != nil {
				return err
			}
			c.Terminate()
			return nil
		}
		if ctx.Err() != nil {
			return nil
		}
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		id := c.Identity.UserID
		if !g.permits(nil, false) {
			outcome = ErrForbidden
			event := v2Audit(ctx, now, key, id, id, "discord.provider", "deny", "membership")
			if err := tx.Audit(event); err != nil {
				return err
			}
			a, err := tx.Account(id, false)
			if err != nil {
				return err
			}
			if a != nil {
				if err := g.observe(ctx, tx, a, now, key); err != nil {
					return err
				}
			}
			c.Terminate()
			return nil
		}
		a, err := tx.Account(id, true)
		if err != nil {
			return err
		}
		audit := v2Audit(ctx, now, key, id, id, "discord.issue", "allow", "approved")
		mutation := ""
		d := a.Device
		switch {
		case a.Disabled || d.Revoked || d.ID != "" && !hmac.Equal(d.PublicKey, c.PublicKey[:]):
			audit.Outcome, audit.Reason = "deny", "device_or_account"
		case d.ID == "":
			d = Device{ID: hex.EncodeToString(deviceID[:16]), AccountID: id, PublicKey: c.PublicKey[:],
				HWIDSignal: hwid, RegisteredAt: now.Lower.Truncate(time.Second)}
			mutation = "discord.device_registered"
		case d.HWIDResetPending:
			d.HWIDSignal, d.HWIDResetPending = hwid, false
			mutation = "discord.device_rebound"
		case !hmac.Equal([]byte(d.HWIDSignal), []byte(hwid)):
			audit.Outcome, audit.Reason = "deny", "device_or_account"
		}
		slot := a.accessSlot(now)
		if audit.Outcome == "allow" && slot == nil {
			outcome = ErrUnavailable
			audit.Outcome, audit.Reason = "deny", "session_cap"
		}
		if audit.Outcome == "allow" {
			if err := g.observe(ctx, tx, a, now, key); err != nil {
				return err
			}
			if mutation != "" {
				event := audit
				event.Action = mutation
				if err := tx.Audit(event); err != nil {
					return err
				}
			}
			a.Device = d
			credentials.putAccess(slot, now, a)
			// Interactive issuance retires the predecessor, leaving other
			// access sessions live. Only rotation/denial retires linked access.
			a.Refresh = V2Refresh{}
			if remember {
				a.Refresh = V2Refresh{V2Token: newV2Token(sha256.Sum256(credentials.refresh), now, a, v2FamilyLifetime),
					LinkedAccess: slot.Digest}
			}
			out, outcome = credentials.result(a, *slot, g), nil
		}
		if err := tx.Audit(audit); err != nil {
			return err
		}
		tx.BeforeCommit(func() error {
			if f.remaining(&work) <= 0 || ctx.Err() != nil {
				return ErrUnauth
			}
			return nil
		})
		c.Terminate()
		return nil
	})
	if err != nil {
		// A cutoff crossed while waiting for the repository stays 401, with
		// the audited liveness write on a detached context.
		if f.remaining(&work) <= 0 {
			return AuthResult{}, f.claimFailure(ctx, work.ID, ErrUnauth)
		}
		if errors.Is(err, ErrUnauth) && !errors.Is(err, ErrUnavailable) {
			return AuthResult{}, ErrUnauth
		}
		return AuthResult{}, ErrUnavailable
	}
	return out, outcome
}

type refreshInput struct {
	Token string `json:"refreshToken"`
	ID    string `json:"challengeId"`
	State string `json:"state"`
	Proof string `json:"deviceProof"`
}

func (p refreshInput) decode() ([32]byte, bool) {
	raw, token := canonicalB64(p.Token, 32)
	defer clear(raw)
	_, id := canonicalB64(p.ID, 16)
	_, state := canonicalB64(p.State, 32)
	_, proof := canonicalB64(p.Proof, 64)
	return sha256.Sum256(raw), token && id && state && proof
}

// elapsed reports that an original cutoff of the claim has really passed, as
// opposed to a fenced clock or a closed flow.
func (f *DiscordV2) elapsed(work *DiscordClaim) bool {
	_, cause := f.livenessAt(work)
	return cause == "expired"
}

// refreshWaitRefusal answers a refresh that could not obtain its lane again.
func (f *DiscordV2) refreshWaitRefusal(work *DiscordClaim) error {
	// Only an elapsed cutoff is expiry; a fenced clock stays retryable.
	if f.elapsed(work) {
		return ErrUnauth
	}
	return refundRefresh()
}

func refundRefresh() error {
	return &APIError{Status: 503, Code: "refresh_not_committed", RetryAfter: 1}
}

func (f *DiscordV2) claimRefresh(ctx context.Context, in refreshInput, digest [32]byte, key []byte) (DiscordClaim, string, error) {
	var work DiscordClaim
	var account string
	err := f.store.UpdateDiscord(ctx, DiscordSelector{ID: in.ID}, func(c *DiscordClaim, tx DiscordTransaction) error {
		// Use one qualified sample for challenge liveness, the accepted-time
		// floor, and the audit timestamp. In particular, equality at the
		// durable floor is valid and AcceptTime advances only newer samples.
		now, err := f.timeSample()
		if err != nil {
			return err
		}
		if c == nil {
			// Denial rows keep the durable floor check they had before.
			if err := tx.AcceptTime(now); err != nil {
				return err
			}
			a, err := tx.Predecessor(digest)
			if err != nil {
				return err
			}
			if a == nil || a.Refresh.Digest == digest {
				return nil
			}
			return tx.Audit(v2Audit(ctx, now, key, a.DiscordID, a.DiscordID, "refresh.proof", "deny", "predecessor_replay"))
		}
		// Cutoff equality retains the existing expiry outcome and takes
		// precedence over accepted-time regression.
		if !f.liveAt(c, now) || c.Operation != "refresh" {
			// A wrong operation/binding is a denial, not expiry. Keep the
			// challenge available for its intended flow; only an elapsed
			// challenge cutoff authorizes terminal cleanup here.
			expired := !c.ExpiresAt.After(now.Upper) || c.Epoch == f.epoch && c.MonoUntil <= now.Mono
			if expired && c.Phase != DiscordTerminal {
				c.Terminate()
			}
			return tx.Audit(f.audit(ctx, c, "refresh.proof", "deny", "challenge_or_binding"))
		}
		// Every live path below validates the floor first; only a strictly
		// newer sample advances it.
		if err := tx.AcceptTime(now); err != nil {
			return err
		}
		a, err := tx.Predecessor(digest)
		if err != nil {
			return err
		}
		if a == nil || a.Refresh.Digest != digest || !verifyV2Proof(c, in.State, in.Proof, a.Device.PublicKey, digest) {
			return tx.Audit(f.audit(ctx, c, "refresh.proof", "deny", "proof_or_predecessor"))
		}
		if a.Refresh.Epoch != now.Epoch && !now.CrossEpoch {
			return ErrUnavailable
		}
		if !a.Refresh.live(now, a, true) {
			return tx.Audit(f.audit(ctx, c, "refresh.proof", "deny", "invalidated_predecessor"))
		}
		if err := tx.Audit(v2Audit(ctx, now, key, a.DiscordID, a.DiscordID, "refresh.claim", "allow", "spent")); err != nil {
			return err
		}
		work, account = *c, a.DiscordID
		c.Terminate()
		return nil
	})
	if err != nil {
		// This transaction can spend the challenge. It never rotates or
		// retires a predecessor, so this response can attest no rotation.
		return DiscordClaim{}, "", refundRefresh()
	}
	if account == "" {
		return DiscordClaim{}, "", ErrUnauth
	}
	return work, account, nil
}

func (f *DiscordV2) rotate(ctx context.Context, work DiscordClaim, account string, digest [32]byte, key []byte) (AuthResult, error) {
	g, err := f.membership(ctx, account)
	if f.elapsed(&work) {
		return AuthResult{}, ErrUnauth
	}
	if f.remaining(&work) <= 0 {
		// A fenced clock or closed flow is not expiry: nothing committed.
		return AuthResult{}, refundRefresh()
	}
	if err != nil {
		if !errors.Is(err, ErrUnauth) {
			return AuthResult{}, refundRefresh()
		}
		// An unqualified role/identity response cannot establish entitlement
		// denial or retire credentials. It leaves the predecessor untouched.
		if err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
			now, err := f.acceptTime(tx)
			if err != nil {
				return err
			}
			return tx.Audit(v2Audit(ctx, now, key, account, account, "refresh.provider", "deny", "provider_authentication"))
		}); err != nil {
			// The challenge may have expired while this audit waited.
			if f.elapsed(&work) {
				return AuthResult{}, ErrUnauth
			}
			return AuthResult{}, refundRefresh()
		}
		return AuthResult{}, ErrUnauth
	}
	credentials, err := newV2Credentials(true)
	if err != nil {
		return AuthResult{}, refundRefresh()
	}
	defer clear(credentials.access)
	defer clear(credentials.refresh)
	var out AuthResult
	outcome := ErrUnauth
	// mutates records that the visit staged work that can rotate or retire.
	visited, mutates := false, false
	err = f.store.UpdateV2(ctx, func(tx V2Transaction) error {
		visited = true
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		a, err := tx.Predecessor(digest)
		if err != nil {
			return err
		}
		if a == nil || a.DiscordID != account {
			return nil
		}
		event := v2Audit(ctx, now, key, account, account, "refresh.rotate", "allow", "current")
		expired := f.elapsed(&work)
		if !expired && f.remaining(&work) <= 0 {
			// Fenced clock or closed flow: roll back, nothing is decided.
			return ErrUnavailable
		}
		if expired || a.Refresh.Digest != digest || !a.Refresh.live(now, a, true) {
			event.Outcome, event.Reason = "deny", "expired_or_replayed"
			return tx.Audit(event)
		}
		mutates = true
		before := *a
		prior := a.Refresh.V2Token
		if err := g.observe(ctx, tx, a, now, key); err != nil {
			return err
		}
		if !g.permits(nil, false) {
			event.Action, event.Outcome, event.Reason = "refresh.retire", "deny", "membership"
			a.retireRefresh()
			outcome = ErrForbidden
		} else {
			slot := a.access(a.Refresh.LinkedAccess)
			if slot == nil {
				slot = a.accessSlot(now)
			}
			if slot == nil {
				event.Outcome, event.Reason = "deny", "session_cap"
				outcome = refundRefresh()
			} else {
				family := a.Refresh.V2Token
				credentials.putAccess(slot, now, a)
				// Preserve the original issuance time, epoch and both family
				// cutoffs. Rotation changes only the digest and access linkage.
				family.Digest = sha256.Sum256(credentials.refresh)
				a.Refresh = V2Refresh{V2Token: family, LinkedAccess: slot.Digest}
				out, outcome = credentials.result(a, *slot, g), nil
			}
		}
		if err := tx.Audit(event); err != nil {
			return err
		}
		tx.BeforeCommit(func() error {
			if f.elapsed(&work) {
				return ErrUnauth
			}
			if f.remaining(&work) <= 0 {
				return ErrUnavailable
			}
			return f.fenceV2Token(now, &before, prior, true)
		})
		return nil
	})
	if err == nil {
		return out, outcome
	}
	if !visited || !mutates || errors.Is(err, ErrV2NotCommitted) {
		// Nothing committed. An elapsed cutoff, including one consumed by the
		// repository lock wait, or a refusal at commit stays a definitive 401.
		if f.elapsed(&work) || errors.Is(err, ErrUnauth) && !errors.Is(err, ErrUnavailable) {
			return AuthResult{}, ErrUnauth
		}
		return AuthResult{}, refundRefresh()
	}
	return AuthResult{}, &APIError{Status: 500, Code: "refresh_outcome_unknown"}
}
