package service

import (
	"context"
	"encoding/hex"
	"sync"
	"time"
)

// SupportDecision is a verified, expiring, single-use support decision that
// authorizes one privileged action (an HWID reset). The reference is an opaque
// hex string and is never free-form or provider PII.
type SupportDecision struct {
	Reference string
	ExpiresAt time.Time
}

// SupportDecisionVerifier confirms a legitimate support decision exists for a
// subject before an HWID reset proceeds, and consumes it so it cannot be
// replayed. The real Discord-ticket verification is BLOCKED / NOT_RUN (no live
// ticket lookup is shipped); owned QA wires the deterministic
// StaticSupportVerifier. A nil verifier fails reset closed.
type SupportDecisionVerifier interface {
	// Verify returns a nonempty, expiring decision for subject, or an error
	// when no legitimate decision exists. It may perform bounded external I/O
	// and must honor ctx. It performs no persistent mutation.
	Verify(context.Context, string) (SupportDecision, error)
	// Consume atomically marks a decision reference used so it cannot be
	// replayed. It fails on a missing, expired or already-consumed reference and
	// is called inside the reset transaction so consumption and the reset commit
	// or roll back together.
	Consume(context.Context, SupportDecision) error
}

// StaticSupportVerifier is the deterministic QA substitute for the BLOCKED
// Discord-ticket verification. Verify issues a fresh random reference for an
// allowed subject with a bounded expiry; Consume marks it single-use.
type StaticSupportVerifier struct {
	mu       sync.Mutex
	Allowed  map[string]bool
	issued   map[string]time.Time
	consumed map[string]bool
	TTL      time.Duration
	Now      func() time.Time
}

func (v *StaticSupportVerifier) now() time.Time {
	if v.Now != nil {
		return v.Now()
	}
	return time.Now()
}

func (v *StaticSupportVerifier) ttl() time.Duration {
	if v.TTL > 0 {
		return v.TTL
	}
	return 5 * time.Minute
}

func (v *StaticSupportVerifier) Verify(_ context.Context, subject string) (SupportDecision, error) {
	if v == nil || !v.Allowed[subject] {
		return SupportDecision{}, ErrForbidden
	}
	raw, err := randomToken()
	if err != nil {
		return SupportDecision{}, ErrUnavailable
	}
	reference := hex.EncodeToString(raw[:16])
	expires := v.now().Add(v.ttl())
	v.mu.Lock()
	if v.issued == nil {
		v.issued = make(map[string]time.Time)
	}
	v.issued[reference] = expires
	v.mu.Unlock()
	return SupportDecision{Reference: reference, ExpiresAt: expires}, nil
}

func (v *StaticSupportVerifier) Consume(_ context.Context, d SupportDecision) error {
	if v == nil {
		return ErrForbidden
	}
	v.mu.Lock()
	defer v.mu.Unlock()
	expires, ok := v.issued[d.Reference]
	if !ok || v.now().After(expires) {
		return ErrForbidden
	}
	if v.consumed[d.Reference] {
		return ErrForbidden
	}
	if v.consumed == nil {
		v.consumed = make(map[string]bool)
	}
	v.consumed[d.Reference] = true
	return nil
}
