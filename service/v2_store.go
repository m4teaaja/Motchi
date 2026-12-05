package service

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"time"
)

const (
	v2AccessLifetime = 5 * time.Minute
	v2FamilyLifetime = 30 * 24 * time.Hour
	v2SessionCap     = 3
)

// ErrV2NotCommitted explicitly attests that a transaction did not commit.
// All unclassified errors from a rotation or retirement transaction are ambiguous.
var ErrV2NotCommitted = errors.New("V2 transaction did not commit")

type V2Time struct {
	Lower, Upper time.Time
	Mono         time.Duration
	Epoch        string
	// CrossEpoch permits use of retained refresh material after a restart.
	CrossEpoch bool
}

type V2Token struct {
	Digest                    [32]byte
	IssuedAt, ExpiresAt       time.Time
	MonoUntil                 time.Duration
	Epoch                     string
	AccountEpoch, DeviceEpoch uint64
}

func (t V2Token) live(now V2Time, a *V2Account, refresh bool) bool {
	return !t.IssuedAt.IsZero() && !a.Disabled && boundDevice(a.Device) &&
		t.AccountEpoch == a.AccountEpoch && t.DeviceEpoch == a.DeviceEpoch &&
		t.ExpiresAt.After(now.Upper) && (t.Epoch == now.Epoch && now.Mono < t.MonoUntil ||
		t.Epoch != now.Epoch && refresh && now.CrossEpoch)
}

type V2Refresh struct {
	V2Token
	LinkedAccess [32]byte
}

// The account aggregate has at most one device, three access sessions and one
// refresh predecessor. These fields belong only to the V2 token namespace.
type V2Account struct {
	DiscordID                 string
	Disabled                  bool
	AccountEpoch, DeviceEpoch uint64
	Device                    Device
	Access                    [v2SessionCap]V2Token
	Refresh                   V2Refresh
	GrantEpoch                string
	GrantRevision             uint64
	GrantMask                 uint8
}

func (a *V2Account) access(digest [32]byte) *V2Token {
	for i := range a.Access {
		if a.Access[i].Digest == digest && !a.Access[i].IssuedAt.IsZero() {
			return &a.Access[i]
		}
	}
	return nil
}

func (a *V2Account) retireRefresh() {
	if linked := a.access(a.Refresh.LinkedAccess); linked != nil {
		*linked = V2Token{}
	}
	a.Refresh = V2Refresh{}
}

func (a *V2Account) accessSlot(now V2Time) *V2Token {
	for i := range a.Access {
		if !a.Access[i].live(now, a, false) {
			return &a.Access[i]
		}
	}
	return nil
}

// V2Transaction resolves only V2 digests, including bounded retired-token
// tombstones for audit. A recognized digest can return an account whose current
// token no longer matches. An unknown digest returns nil without error. Account
// returns nil on a miss unless create is true. Returned aggregates are mutable
// transaction-owned copies, including when multiple selectors reach one account.
type V2Transaction interface {
	Access([32]byte) (*V2Account, error)
	Predecessor([32]byte) (*V2Account, error)
	Account(discordID string, create bool) (*V2Account, error)
	// ConsumeSupportDecision records a verified, expiring support reference in
	// the same transaction as the protected reset. It is idempotently rejected
	// after the first committed use and is rolled back with the reset.
	ConsumeSupportDecision(reference, subject string, generation uint64, expiresAt, now time.Time) error
	// AcceptTime rejects unreconciled state and a lower bound beneath the
	// durable accepted floor. Advance the floor atomically with this commit.
	AcceptTime(V2Time) error
	// BeforeCommit registers a final liveness fence under store serialization.
	BeforeCommit(func() error)
	// Audit stages bounded required records. The repository checks primary
	// availability at commit, after staging all events in the decision.
	// A rollback preserves staged denials independently. Failure of both
	// stores fences mandatory admission until verified reconciliation.
	Audit(DiscordAudit) error
}

// UpdateV2 serializes all V2 authorization, mutation and response-start
// checks with UpdateDiscord on the same account/device/token records. Do
// not implicitly retry the callback. Return ErrV2NotCommitted only if no
// commit is certain. A guarded response-start callback performs no network IO.
type V2Repository interface {
	DiscordRepository
	UpdateV2(context.Context, func(V2Transaction) error) error
	// GuardV2 calls its read-only callback under the same serialization
	// guard, after confirming the repository is still reconciled. It must
	// not return a new failure after the callback commits a response.
	GuardV2(context.Context, [32]byte, func(*V2Account, time.Time) error) error
}

func (f *DiscordV2) timeSample() (V2Time, error) {
	f.timeMu.Lock()
	defer f.timeMu.Unlock()
	lower, upper, mono, ok := f.qualifiedTime()
	if !ok || lower.IsZero() || upper.Before(lower) || mono < f.lastMono || lower.Before(f.lastUTC) {
		f.clockUnavailable.Store(true)
		f.closed.Store(true)
		return V2Time{}, ErrUnavailable
	}
	if f.closed.Load() {
		return V2Time{}, ErrUnavailable
	}
	f.lastMono, f.lastUTC = mono, lower.UTC()
	return V2Time{Lower: lower.UTC(), Upper: upper.UTC(), Mono: mono, Epoch: f.epoch, CrossEpoch: f.crossEpoch}, nil
}

func (f *DiscordV2) acceptTime(tx V2Transaction) (V2Time, error) {
	now, err := f.timeSample()
	if err != nil {
		return now, err
	}
	return now, tx.AcceptTime(now)
}

func (f *DiscordV2) fenceV2Token(accepted V2Time, account *V2Account, token V2Token, refresh bool) error {
	now, err := f.timeSample()
	if err != nil || now.Lower.Before(accepted.Lower) {
		return ErrUnavailable
	}
	if !token.live(now, account, refresh) {
		return ErrUnauth
	}
	return nil
}

func newV2Token(digest [32]byte, now V2Time, a *V2Account, ttl time.Duration) V2Token {
	return V2Token{Digest: digest, IssuedAt: now.Lower, ExpiresAt: now.Lower.Add(ttl).Truncate(time.Second),
		MonoUntil: now.Mono + ttl, Epoch: now.Epoch, AccountEpoch: a.AccountEpoch, DeviceEpoch: a.DeviceEpoch}
}

func v2Audit(ctx context.Context, now V2Time, key []byte, actor, subject, action, outcome, reason string) DiscordAudit {
	pseudonym := func(id string) string {
		h := hmac.New(sha256.New, key)
		_, _ = h.Write([]byte("v2.account:" + id))
		return hex.EncodeToString(h.Sum(nil)[:16])
	}
	return DiscordAudit{At: now.Lower, RequestID: RequestIDFromContext(ctx), Actor: pseudonym(actor),
		Subject: pseudonym(subject), Action: action, Outcome: outcome, Reason: reason}
}
