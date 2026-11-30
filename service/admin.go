package service

import (
	"context"
	"time"
)

type AdminCommands interface {
	List(context.Context, string, string) ([]DeviceView, error)
	ResetDeviceHWID(context.Context, string, string, string) error
	RevokeAccountDevice(context.Context, string, string, string) error
	DisableAccount(context.Context, string, string, string) error
}
type AdminService struct {
	Identity *IdentityService
	Repo     Repository
	// SupportVerifier gates the legacy HWID reset. A nil verifier fails the
	// reset closed; a verified, expiring decision is required and consumed.
	SupportVerifier SupportDecisionVerifier
}

func (a *AdminService) authorize(ctx context.Context, token string) (Account, error) {
	if a == nil || a.Identity == nil || a.Repo == nil {
		return Account{}, ErrUnavailable
	}
	auth, err := a.Identity.authorize(ctx, token, nil, true)
	return auth.account, err
}
func (a *AdminService) List(ctx context.Context, token, discordID string) ([]DeviceView, error) {
	if _, err := a.authorize(ctx, token); err != nil {
		return nil, err
	}
	account, err := a.Repo.AccountByDiscord(ctx, discordID)
	if err != nil {
		return nil, err
	}
	devices, err := a.Repo.ListDevices(ctx, account.ID)
	if err != nil {
		return nil, err
	}
	out := make([]DeviceView, 0, len(devices))
	for _, d := range devices {
		out = append(out, DeviceView{ID: d.ID, HWIDRegistered: d.HWIDSignal != "", Revoked: d.Revoked, RegisteredAt: d.RegisteredAt})
	}
	if _, err = a.Identity.localSession(ctx, token); err != nil {
		return nil, err
	}
	return out, nil
}
func (a *AdminService) ResetDeviceHWID(ctx context.Context, token, discordID, reason string) error {
	actor, err := a.authorize(ctx, token)
	if err != nil {
		return err
	}
	if len(reason) < 8 || len(reason) > 256 {
		return ErrInvalid
	}
	account, err := a.Repo.AccountByDiscord(ctx, discordID)
	if err != nil {
		return err
	}
	// The legacy command is gated by a verified, expiring, single-use support
	// decision bound to the account generation, just like the V2 route. An
	// admin bearer alone never suffices.
	if a.SupportVerifier == nil {
		return ErrUnavailable
	}
	generation := uint64(account.Epoch)
	decision, err := a.SupportVerifier.Verify(ctx, discordID, generation)
	if err != nil {
		return err
	}
	if decision.Reference == "" {
		return ErrForbidden
	}
	if decision.ExpiresAt.IsZero() || !decision.ExpiresAt.After(time.Now()) {
		return ErrForbidden
	}
	if err := a.SupportVerifier.Consume(ctx, decision, generation); err != nil {
		return err
	}
	if _, err = a.Identity.localSession(ctx, token); err != nil {
		return err
	}
	return a.Repo.ResetHWID(ctx, account.ID, actor.DiscordID, reason, decision.Reference)
}
func (a *AdminService) RevokeAccountDevice(ctx context.Context, token, discordID, reason string) error {
	actor, err := a.authorize(ctx, token)
	if err != nil {
		return err
	}
	if len(reason) < 8 || len(reason) > 256 {
		return ErrInvalid
	}
	account, err := a.Repo.AccountByDiscord(ctx, discordID)
	if err != nil {
		return err
	}
	if _, err = a.Identity.localSession(ctx, token); err != nil {
		return err
	}
	return a.Repo.RevokeDevice(ctx, account.ID, actor.DiscordID, reason)
}
func (a *AdminService) DisableAccount(ctx context.Context, token, discordID, reason string) error {
	actor, err := a.authorize(ctx, token)
	if err != nil {
		return err
	}
	if len(reason) < 8 || len(reason) > 256 {
		return ErrInvalid
	}
	account, err := a.Repo.AccountByDiscord(ctx, discordID)
	if err != nil {
		return err
	}
	if _, err = a.Identity.localSession(ctx, token); err != nil {
		return err
	}
	return a.Repo.DisableAccount(ctx, account.ID, actor.DiscordID, reason)
}
func containsRole(ids []string, want string) bool {
	for _, id := range ids {
		if id == want {
			return true
		}
	}
	return false
}
