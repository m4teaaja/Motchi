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
	TargetName           string
	Bundle               MetadataBundle
	Host                 policy.Host
	Now                  time.Time
	RequireApplicability bool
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

// ApplicabilityTarget exposes the separate signed expiry and target binding
// authenticated by VerifyApplicable. V2 publication requires this proof and
// carries the earliest TUF/applicability expiry into the pending offer.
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
	bundle := tuf.Bundle{Root: v.rootBytes, Timestamp: b.Timestamp, Snapshot: b.Snapshot,
		Targets: b.Targets, Channel: b.Channel}
	var target tuf.VerifiedTarget
	if req.RequireApplicability {
		target, err = tuf.VerifyApplicable(v.root, bundle, req.Host, req.TargetName, now)
	} else {
		target, err = tuf.Verify(v.root, bundle, req.Host, req.TargetName, now)
	}
	if err != nil {
		return nil, err
	}
	if req.RequireApplicability {
		// This metadata-only locked check is deliberately before Download. A
		// stale or replayed assignment descriptor must not trigger a target GET.
		if err := v.store.CheckApplicable(ctx, req.Host.Environment, target.Roles,
			target.Identity, target.Custom, target.Applicability, target.Expires); err != nil {
			return nil, err
		}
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
func (v releaseTarget) ApplicabilityExpiresAt() time.Time     { return v.target.Applicability.Expires }
func (v releaseTarget) ApplicabilityIdentity() policy.TargetIdentity {
	return v.target.Applicability.Target
}
func (v releaseTarget) ApplicabilityChannel() Channel {
	return Channel(v.target.Applicability.Channel)
}

func (v releaseTarget) VerifyPayload(data []byte) error {
	return v.target.VerifyBytes(string(v.TargetChannel())+"/"+v.target.Identity.Name, data)
}

func (v releaseTarget) Commit(ctx context.Context) (time.Time, error) {
	t := v.target
	var err error
	if t.Applicability.AssignmentTarget.Name != "" {
		err = v.store.AcceptApplicable(ctx, t.Custom.Environment, t.Roles, t.Identity,
			t.Custom, t.Applicability, t.Expires)
	} else {
		err = v.store.Accept(ctx, t.Custom.Environment, t.Roles, t.Identity, t.Custom, t.Expires)
	}
	if err != nil {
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
	if t.Applicability.AssignmentTarget.Name != "" {
		app, exists := state.Applicable[t.Custom.Channel]
		if !exists || app.Assignment != t.Applicability.AssignmentTarget || app.Target != t.Identity ||
			app.Promotion != t.Custom.Promotion || app.ChannelRole != t.Roles.Channel ||
			app.ExpiresAt != t.Applicability.Expires.UTC().Format("2006-01-02T15:04:05Z") {
			return time.Time{}, policy.ErrRollback
		}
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
	if v.target.Applicability.AssignmentTarget.Name != "" {
		app, exists := state.Applicable[v.target.Custom.Channel]
		if !exists || app.Assignment != v.target.Applicability.AssignmentTarget || app.Target != v.target.Identity ||
			app.Promotion != v.target.Custom.Promotion || app.ChannelRole != v.target.Roles.Channel ||
			app.ExpiresAt != v.target.Applicability.Expires.UTC().Format("2006-01-02T15:04:05Z") {
			return policy.ErrRollback
		}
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
