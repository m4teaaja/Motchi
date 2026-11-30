package provisioner

import (
	"bytes"
	"context"
	"errors"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

// ShellTrust is populated from the reviewed shell installation and host probe.
// Store must already be enrolled with Root. The service cannot set these inputs.
type ShellTrust struct {
	StagingRoot string
	Root        policy.MetadataIdentity
	RootBytes   []byte
	Host        policy.Host
	Store       policy.Store
}

type VerificationRequest struct {
	TargetName string
	Bundle     MetadataBundle
	Host       policy.Host
	Now        time.Time
}

type TargetVerifier interface {
	Verify(context.Context, VerificationRequest) (VerifiedTarget, error)
}

type VerifiedTarget interface {
	TargetIdentity() policy.TargetIdentity
	TargetChannel() Channel
	VerifyPayload([]byte) error
	ExpiresAt() time.Time
	// Commit records durable rollback floors after the exact payload is verified.
	// The returned effective time includes the persisted clock floor.
	Commit(context.Context) (time.Time, error)
}

// CurrentTarget is implemented by the S05 verifier result so the helper can
// recheck trusted time, root identity and accepted floors at publication and
// nonce claim. Test verifiers may omit it; production construction may not.
// The context bounds the snapshot so a blocked store cannot hold custody or
// cancellation hostage; it carries the offer's remaining-validity deadline.
type CurrentTarget interface {
	Revalidate(context.Context, time.Time) error
}

// ApplicabilityTarget is implemented by verifiers that authenticate a distinct
// signed release-applicability expiry bound to the exact target and channel.
// V2 publication requires it: commitReady carries the earliest of the two into
// the pending offer and rejects a verifier result without authenticated
// applicability (zero offers). The production S05 verifier (releaseTarget)
// intentionally does NOT implement it: it has no separately authenticated
// applicability, so claiming the TUF expiry as applicability would let an
// earlier signed applicability lapse while an offer stays valid. Until S07
// supplies signed evidence expiry, production publication fails closed.
type ApplicabilityTarget interface {
	ApplicabilityExpiresAt() time.Time
	ApplicabilityIdentity() policy.TargetIdentity
	ApplicabilityChannel() Channel
}

type releaseVerifier struct {
	root      policy.MetadataIdentity
	rootBytes []byte
	store     policy.Store
}

func (v releaseVerifier) Verify(ctx context.Context, req VerificationRequest) (VerifiedTarget, error) {
	state, err := v.store.Snapshot(ctx)
	if err != nil {
		return nil, err
	}
	if state.Environment != req.Host.Environment || state.Root != v.root {
		return nil, policy.ErrRollback
	}
	now, err := v.store.ClockPolicy.Check(req.Now, state.LastTrustedNano)
	if err != nil {
		return nil, err
	}
	b := req.Bundle
	// V1 serves a root resource. If present, it must match the enrolled
	// bytes exactly. The verifier always uses the shell's copy.
	if len(b.Root) != 0 && !bytes.Equal(b.Root, v.rootBytes) {
		return nil, tuf.ErrBinding
	}
	target, err := tuf.Verify(v.root, tuf.Bundle{
		Root: v.rootBytes, Timestamp: b.Timestamp, Snapshot: b.Snapshot,
		Targets: b.Targets, Channel: b.Channel,
	}, req.Host, req.TargetName, now)
	if err != nil {
		return nil, err
	}
	return releaseTarget{target: target, store: v.store}, nil
}

type releaseTarget struct {
	target tuf.VerifiedTarget
	store  policy.Store
}

func (v releaseTarget) TargetIdentity() policy.TargetIdentity { return v.target.Identity }
func (v releaseTarget) TargetChannel() Channel                { return v.target.Custom.Channel }
func (v releaseTarget) ExpiresAt() time.Time                  { return v.target.Expires }

func (v releaseTarget) VerifyPayload(data []byte) error {
	return v.target.VerifyBytes(string(v.TargetChannel())+"/"+v.target.Identity.Name, data)
}

func (v releaseTarget) Commit(ctx context.Context) (time.Time, error) {
	t := v.target
	if err := v.store.Accept(ctx, t.Custom.Environment, t.Roles, t.Identity, t.Custom, t.Expires); err != nil {
		return time.Time{}, err
	}
	state, err := v.store.Snapshot(ctx)
	if err != nil {
		return time.Time{}, err
	}
	// Reject a concurrent replacement between commit and publication.
	if state.Root != t.Roles.Root {
		return time.Time{}, policy.ErrRollback
	}
	own, ok := state.Accepted[t.Custom.Channel]
	if !ok || own.Target != t.Identity || own.Roles != t.Roles || own.Promotion != t.Custom.Promotion {
		return time.Time{}, policy.ErrRollback
	}
	for _, accepted := range state.Accepted {
		if accepted.Roles.Timestamp.Version > t.Roles.Timestamp.Version ||
			accepted.Roles.Snapshot.Version > t.Roles.Snapshot.Version ||
			accepted.Roles.Targets.Version > t.Roles.Targets.Version {
			return time.Time{}, policy.ErrRollback
		}
	}
	return v.store.ClockPolicy.Check(v.store.Clock.Now(), state.LastTrustedNano)
}

func (v releaseTarget) Revalidate(ctx context.Context, sample time.Time) error {
	state, err := v.store.Snapshot(ctx)
	if err != nil {
		return err
	}
	if state.Root != v.target.Roles.Root || state.Environment != v.target.Custom.Environment {
		return policy.ErrRollback
	}
	accepted, ok := state.Accepted[v.target.Custom.Channel]
	if !ok || accepted.Target != v.target.Identity || accepted.Roles != v.target.Roles || accepted.Promotion != v.target.Custom.Promotion {
		return policy.ErrRollback
	}
	for _, floor := range state.Accepted {
		if floor.Roles.Timestamp.Version > v.target.Roles.Timestamp.Version ||
			floor.Roles.Snapshot.Version > v.target.Roles.Snapshot.Version ||
			floor.Roles.Targets.Version > v.target.Roles.Targets.Version {
			return policy.ErrRollback
		}
	}
	now, err := v.store.ClockPolicy.Check(sample, state.LastTrustedNano)
	if err != nil {
		return err
	}
	return policy.CheckExpiry(now, v.target.Expires)
}

func releaseFailure(err error) *Failure {
	var code ErrorCode
	switch {
	case errors.Is(err, policy.ErrExpired):
		code = CodeMetadataExpired
	case errors.Is(err, policy.ErrRollback):
		code = CodeRollback
	case errors.Is(err, tuf.ErrTarget):
		code = CodeNoTarget
	case errors.Is(err, context.Canceled), errors.Is(err, context.DeadlineExceeded):
		return classify(StageVerifyMetadata, err)
	default:
		code = CodeMetadataInvalid
	}
	return failure(StageVerifyMetadata, code, err)
}
