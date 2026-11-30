package service

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
)

// SupportDecisionVerifier confirms a legitimate support decision exists for a
// subject before an HWID reset proceeds. The real Discord-ticket verification
// is BLOCKED / NOT_RUN (no live ticket lookup is shipped); owned QA wires the
// deterministic StaticSupportVerifier. A nil verifier fails reset closed.
type SupportDecisionVerifier interface {
	// VerifySupportDecision returns an opaque decision reference for audit when
	// a verified support decision exists for subject, or an error otherwise.
	VerifySupportDecision(ctx context.Context, subject string) (string, error)
}

// StaticSupportVerifier is the deterministic QA substitute for the BLOCKED
// Discord-ticket verification. It acknowledges a fixed subject set and returns
// an opaque keyed reference. Key must be provisioned alongside V2BindingKey.
type StaticSupportVerifier struct {
	Key     []byte
	Allowed map[string]bool
}

func (v StaticSupportVerifier) VerifySupportDecision(_ context.Context, subject string) (string, error) {
	if !v.Allowed[subject] {
		return "", ErrForbidden
	}
	h := hmac.New(sha256.New, v.Key)
	_, _ = h.Write([]byte("support.decision:" + subject))
	return hex.EncodeToString(h.Sum(nil)[:16]), nil
}
