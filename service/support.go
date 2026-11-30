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
	// Generation binds the decision to the subject's device generation at
	// verification time. A reset rejects a decision whose generation no longer
	// matches the subject's current device generation, so a decision verified
	// against an earlier device state cannot be replayed after a reset.
	Generation uint64
}

// SupportDecisionVerifier confirms a legitimate support decision exists for a
// subject before an HWID reset proceeds, and consumes it so it cannot be
// replayed. The real Discord-ticket verification is BLOCKED / NOT_RUN (no live
// ticket lookup is shipped); owned QA wires the deterministic
// StaticSupportVerifier. A nil verifier fails reset closed.
type SupportDecisionVerifier interface {
	// Verify returns a nonempty, expiring decision bound to the given device
	// generation for subject, or an error when no legitimate decision exists.
	// It may perform bounded external I/O and must honor ctx. It performs no
	// persistent mutation.
	Verify(context.Context, string, uint64) (SupportDecision, error)
	// Consume atomically marks a decision reference used so it cannot be
	// replayed. It fails on a missing, expired, already-consumed reference or a
	// generation that no longer matches, and is called inside the reset
	// transaction so consumption and the reset commit or roll back together.
	Consume(context.Context, SupportDecision, uint64) error
}

// StaticSupportVerifier is the deterministic QA substitute for the BLOCKED
// Discord-ticket verification. Verify issues a fresh random reference bound to
// the supplied device generation with a bounded expiry; Consume marks it
// single-use and rejects a mismatched generation.
type StaticSupportVerifier struct {
	mu       sync.Mutex
	Allowed  map[string]bool
	issued   map[string]issuedDecision
	consumed map[string]bool
	TTL      time.Duration
	Now      func() time.Time
}

type issuedDecision struct {
	expires    time.Time
	generation uint64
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

func (v *StaticSupportVerifier) Verify(_ context.Context, subject string, generation uint64) (SupportDecision, error) {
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
		v.issued = make(map[string]issuedDecision)
	}
	v.issued[reference] = issuedDecision{expires: expires, generation: generation}
	v.mu.Unlock()
	return SupportDecision{Reference: reference, ExpiresAt: expires, Generation: generation}, nil
}

func (v *StaticSupportVerifier) Consume(_ context.Context, d SupportDecision, generation uint64) error {
	if v == nil {
		return ErrForbidden
	}
	v.mu.Lock()
	defer v.mu.Unlock()
	issued, ok := v.issued[d.Reference]
	if !ok || v.now().After(issued.expires) || issued.generation != generation || d.Generation != generation {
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
