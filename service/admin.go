package service

import "context"

type AdminCommands interface {
	List(context.Context, string, string) ([]DeviceView, error)
	ResetDeviceHWID(context.Context, string, string, string) error
	RevokeAccountDevice(context.Context, string, string, string) error
	DisableAccount(context.Context, string, string, string) error
}
type AdminService struct {
	Identity *IdentityService
	Repo     Repository
}

func (a *AdminService) authorize(ctx context.Context, token string) (Account, error) {
	if a == nil || a.Identity == nil || a.Repo == nil {
		return Account{}, ErrUnavailable
	}
	account, _, _, err := a.Identity.Authorize(ctx, token, nil)
	if err != nil {
		return Account{}, err
	}
	membership, err := a.Identity.Discord.Membership(ctx, account.DiscordID)
	if err != nil {
		return Account{}, ErrUnavailable
	}
	if !membership.InGuild || !containsRole(membership.RoleIDs, a.Identity.Config.Roles.Admin) {
		return Account{}, ErrForbidden
	}
	return account, nil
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
	return a.Repo.ResetHWID(ctx, account.ID, actor.DiscordID, reason)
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
