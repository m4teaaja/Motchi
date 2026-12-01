package service

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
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
	// reset closed; the repository atomically consumes a verified decision.
	SupportVerifier SupportDecisionVerifier
}

type supportDecisionPreauthorizer interface {
	preauthorizeSupportDecision(context.Context, string, SupportDecision) error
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
	// Verify outside repository serialization. ResetHWID rechecks the exact
	// account generation and consumes this decision in the reset/audit transaction.
	if a.SupportVerifier == nil {
		return ErrUnavailable
	}
	generation := uint64(account.Epoch)
	decision, err := a.SupportVerifier.Verify(ctx, discordID, generation)
	if err != nil {
		return err
	}
	ref, decodeErr := hex.DecodeString(decision.Reference)
	if decodeErr != nil || len(ref) != 16 || hex.EncodeToString(ref) != decision.Reference || decision.Generation != generation {
		return ErrForbidden
	}
	if decision.ExpiresAt.IsZero() || !decision.ExpiresAt.After(time.Now()) {
		return ErrForbidden
	}
	if _, err = a.Identity.localSession(ctx, token); err != nil {
		return err
	}
	// Durable SQL resets accept only a decision row issued by the configured
	// verifier. The mutation transaction consumes that row exactly once.
	if preauth, ok := a.Repo.(supportDecisionPreauthorizer); ok {
		if err = preauth.preauthorizeSupportDecision(ctx, account.ID, decision); err != nil {
			return err
		}
	}
	raw, err := base64.RawURLEncoding.Strict().DecodeString(token)
	if err != nil || len(raw) != 32 {
		return ErrUnauth
	}
	actorDigest := sha256.Sum256(raw)
	return a.Repo.ResetHWID(ctx, account.ID, actor.DiscordID, reason, generation, decision, actorDigest[:])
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
