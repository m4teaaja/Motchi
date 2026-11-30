package service

import (
	"context"
	"encoding/hex"
	"errors"
	"net/http"
	"time"
)

func (s *Server) v2Authorize(ctx context.Context, b v2Bearer, channel *Channel, delivery bool) (v2Grant, error) {
	f := s.DiscordV2
	g, providerErr := f.membership(ctx, b.account)
	outcome := error(ErrUnauth)
	err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		a, err := tx.Access(b.digest)
		if err != nil || !b.sameAccount(a) {
			return err
		}
		t := a.access(b.digest)
		if t == nil || !t.live(now, a, false) {
			event := v2Audit(ctx, now, s.Config.V2BindingKey, b.account, b.account, "bearer.authorization", "deny", "invalidated")
			return tx.Audit(event)
		}
		if providerErr != nil {
			outcome = ErrUnavailable
			if errors.Is(providerErr, ErrUnauth) || errors.Is(providerErr, ErrForbidden) {
				return tx.Audit(v2Audit(ctx, now, s.Config.V2BindingKey, b.account, b.account, "delivery.authorization", "deny", "provider_authentication"))
			}
			return nil
		}
		if err := g.observe(ctx, tx, a, now, s.Config.V2BindingKey); err != nil {
			return err
		}
		if !g.permits(channel, false) || delivery && g.mask&7 == 0 {
			outcome = ErrForbidden
			return tx.Audit(v2Audit(ctx, now, s.Config.V2BindingKey, b.account, b.account, "delivery.authorization", "deny", "current_grant"))
		} else {
			outcome = nil
		}
		return nil
	})
	if err != nil {
		return g, ErrUnavailable
	}
	return g, outcome
}

func (s *Server) v2Guard(ctx context.Context, b v2Bearer, channel *Channel, delivery bool, g v2Grant, commit func(v2Grant) error) error {
	f := s.DiscordV2
	return f.store.GuardV2(ctx, b.digest, func(a *V2Account, floor time.Time) error {
		now, err := f.timeSample()
		if err != nil || now.Lower.Before(floor) || ctx.Err() != nil {
			return ErrUnavailable
		}
		if !b.sameAccount(a) {
			return ErrUnauth
		}
		t := a.access(b.digest)
		if t == nil || !t.live(now, a, false) {
			return ErrUnauth
		}
		if a.GrantEpoch != g.epoch || a.GrantRevision < g.revision {
			return ErrUnavailable
		}
		g.mask = a.GrantMask
		if !g.permits(channel, false) || delivery && g.mask&7 == 0 {
			return ErrForbidden
		}
		return commit(g)
	})
}

func (s *Server) v2FinalError(ctx context.Context, b v2Bearer, err error) error {
	switch {
	case errors.Is(err, ErrUnauth):
		return s.v2DeliveryDenial(ctx, b, err, "invalidated")
	case errors.Is(err, ErrForbidden):
		return s.v2DeliveryDenial(ctx, b, err, "current_grant")
	default:
		return err
	}
}

func (s *Server) v2DeliveryDenial(ctx context.Context, b v2Bearer, denial error, reason string) error {
	f := s.DiscordV2
	if err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		return tx.Audit(v2Audit(ctx, now, s.Config.V2BindingKey, b.account, b.account, "delivery.authorization", "deny", reason))
	}); err != nil {
		return ErrUnavailable
	}
	return denial
}
func v2ProtectedError(w http.ResponseWriter, err error) {
	var api *APIError
	if errors.As(err, &api) {
		fail(w, api.Status, api.Code, api.RetryAfter)
		return
	}
	fromErr(w, err)
}

func (s *Server) v2Protected(w http.ResponseWriter, r *http.Request) {
	target, action, admin := v2AdminPath(r.URL.Path)
	if !admin {
		action = "session.revoke"
	}
	if r.Method == http.MethodPost {
		var in struct {
			Reason string `json:"reason"`
		}
		if !decodeJSONBody(w, r, &in, strictV2JSON) {
			return
		}
		if len(in.Reason) < 8 || len(in.Reason) > 256 {
			fail(w, 400, "invalid_request", 0)
			return
		}
		// Audit a bounded action category. Free-form reason may carry PII.
	}
	b, err := s.v2Lookup(r)
	if err != nil {
		v2ProtectedError(w, err)
		return
	}
	ctx := r.Context()
	lane := LaneRequest{ID: RequestIDFromContext(ctx), Source: clientSource(r), Account: b.account}
	if !s.protectedLane.Acquire(ctx, lane) {
		fromErr(w, ErrUnavailable)
		return
	}
	defer s.protectedLane.ReleaseAndDispatch(lane.ID)
	devices, err := s.v2ProtectedCommit(ctx, b, target, action, admin)
	if err != nil {
		v2ProtectedError(w, err)
		return
	}
	if action == "devices" {
		writeJSON(w, 200, struct {
			Devices []DeviceView `json:"devices"`
		}{Devices: devices})
		return
	}
	w.WriteHeader(204)
}

func (s *Server) v2ProtectedCommit(ctx context.Context, b v2Bearer, target, action string, admin bool) ([]DeviceView, error) {
	f := s.DiscordV2
	g, providerErr := f.membership(ctx, b.account)
	localAuthErr := error(nil)
	if admin && action == "devices/hwid-reset" {
		b, localAuthErr = s.v2Resolve(ctx, b)
	}
	if !admin {
		target = b.account
	}
	var supportDecision SupportDecision
	var supportErr error
	if admin && action == "devices/hwid-reset" && localAuthErr == nil && providerErr == nil && g.permits(nil, true) {
		// Read the generation under repository serialization, release that lock,
		// then perform support verification. The final transaction rechecks the
		// generation and consumes the reference atomically with reset+audit.
		var generation uint64
		var found bool
		if s.SupportVerifier == nil {
			supportErr = ErrUnavailable
		} else if err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
			subject, err := tx.Account(target, false)
			if err != nil {
				return err
			}
			if subject != nil {
				generation, found = subject.DeviceEpoch, true
			}
			return nil
		}); err != nil {
			supportErr = ErrUnavailable
		} else if !found {
			supportErr = ErrNotFound
		} else {
			supportDecision, supportErr = s.SupportVerifier.Verify(ctx, target, generation)
			if supportErr == nil {
				ref, decodeErr := hex.DecodeString(supportDecision.Reference)
				if len(ref) != 16 || decodeErr != nil || hex.EncodeToString(ref) != supportDecision.Reference ||
					supportDecision.Generation != generation || supportDecision.ExpiresAt.IsZero() || !supportDecision.ExpiresAt.After(time.Now()) {
					supportErr = ErrForbidden
				}
			}
		}
	}
	devices := make([]DeviceView, 0, 1)
	outcome := error(ErrUnauth)
	mutationAttempt := false
	err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		a, err := tx.Access(b.digest)
		if err != nil {
			return err
		}
		kind := action
		if admin {
			kind = "admin." + action
		}
		event := v2Audit(ctx, now, s.Config.V2BindingKey, b.account, target, kind, "deny", "invalidated")
		if !b.sameAccount(a) {
			return tx.Audit(event)
		}
		token := a.access(b.digest)
		if token == nil || !token.live(now, a, false) {
			return tx.Audit(event)
		}
		if providerErr != nil || localAuthErr != nil {
			outcome, event.Reason = ErrUnavailable, "provider_unavailable"
			if localAuthErr != nil {
				outcome, event.Reason = localAuthErr, "invalidated"
			}
			return tx.Audit(event)
		}
		if !g.permits(nil, admin) {
			outcome, event.Reason = ErrForbidden, "current_grant"
			if err := tx.Audit(event); err != nil {
				return err
			}
			return g.observe(ctx, tx, a, now, s.Config.V2BindingKey)
		}
		if err := g.observe(ctx, tx, a, now, s.Config.V2BindingKey); err != nil {
			return err
		}
		fence := *token
		before := *a
		tx.BeforeCommit(func() error { return f.fenceV2Token(now, &before, fence, false) })
		event.Outcome, event.Reason = "allow", "authorized"
		if !admin {
			mutationAttempt = true
			*token = V2Token{}
			outcome = nil
			return tx.Audit(event)
		}

		subject, err := tx.Account(target, false)
		if err != nil {
			return err
		}
		if subject == nil {
			outcome, event.Outcome, event.Reason = ErrNotFound, "deny", "unknown_account"
			return tx.Audit(event)
		}
		d := &subject.Device
		if action == "devices" {
			if d.ID != "" {
				devices = append(devices, DeviceView{ID: d.ID, HWIDRegistered: d.HWIDSignal != "",
					Revoked: d.Revoked, RegisteredAt: d.RegisteredAt.UTC().Truncate(time.Second)})
			}
			outcome = nil
			return tx.Audit(event)
		}
		if subject.Disabled || action != "disable" && (d.Revoked || d.HWIDResetPending && action == "devices/hwid-reset") {
			outcome, event.Outcome, event.Reason = ErrForbidden, "deny", "binding_state"
			return tx.Audit(event)
		}
		if d.ID == "" && action != "disable" {
			outcome, event.Outcome, event.Reason = ErrNotFound, "deny", "unknown_device"
			return tx.Audit(event)
		}
		switch action {
		case "devices/hwid-reset":
			// An admin bearer alone is never sufficient. The admin grant is
			// checked before any verifier work; a nil verifier fails closed; a
			// missing, empty, expired or refused decision is audited as a deny.
			// The decision is verified, bound to the device generation, consumed
			// and audited inside the reset transaction so consumption and the
			// reset commit or roll back together.
			if supportErr != nil {
				if errors.Is(supportErr, ErrUnavailable) {
					outcome, event.Outcome, event.Reason = ErrUnavailable, "deny", "support_unavailable"
				} else {
					outcome, event.Outcome, event.Reason = ErrForbidden, "deny", "support_decision"
				}
				return tx.Audit(event)
			}
			if supportDecision.Generation != subject.DeviceEpoch ||
				tx.ConsumeSupportDecision(supportDecision.Reference, target, subject.DeviceEpoch, supportDecision.ExpiresAt, now.Upper) != nil {
				outcome, event.Outcome, event.Reason = ErrForbidden, "deny", "support_decision"
				return tx.Audit(event)
			}
			event.Decision = supportDecision.Reference
			d.HWIDSignal, d.HWIDResetPending = "", true
			subject.DeviceEpoch++
		case "devices/revoke":
			d.Revoked = true
			subject.DeviceEpoch++
		case "disable":
			subject.Disabled = true
			subject.AccountEpoch++
		}
		mutationAttempt = true
		clear(subject.Access[:])
		subject.Refresh = V2Refresh{}
		outcome = nil
		return tx.Audit(event)
	})
	if err != nil {
		if errors.Is(err, ErrV2NotCommitted) && errors.Is(err, ErrUnauth) {
			_, auditErr := s.v2Resolve(ctx, b)
			if auditErr == nil {
				auditErr = ErrUnavailable
			}
			return nil, auditErr
		}
		if mutationAttempt && !errors.Is(err, ErrV2NotCommitted) {
			return nil, &APIError{Status: 500, Code: "internal_error"}
		}
		return nil, ErrUnavailable
	}
	return devices, outcome
}
