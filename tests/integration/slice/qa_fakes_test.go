package slice_test

import (
	"context"
	"sync"
	"sync/atomic"

	svc "github.com/m4teaaja/Motchi/service"
)

const (
	qaAccount  = "123456789012345678"
	qaUsername = "qa-owner"
	qaGuildID  = "9001"
	roleCust   = "1"
	roleBeta   = "2"
	roleDev    = "3"
	roleAdmin  = "4"
	qaOAuthTok = "opaque-disposable-oauth-token"
	qaSecret   = "disposable-provider-secret"
	qaBot      = "disposable-bot-token"
	qaIssuer   = "motchi.qa"
	qaAudience = "motchi.startup.qa"
)

// fakeDiscord is the deterministic DiscordClient (REST) for owned QA. The token
// redemption endpoint is served separately through the enrolled transport.
type fakeDiscord struct {
	mu            sync.Mutex
	roles         map[string][]string
	members       map[string]bool
	identityCalls atomic.Int32
	memberCalls   atomic.Int32
	identityErr   error
	membershipErr error
	// Calls that returned the injected membership outage.
	membershipOutages atomic.Int32
}

func newFakeDiscord() *fakeDiscord {
	return &fakeDiscord{
		roles:   map[string][]string{qaAccount: {roleDev}},
		members: map[string]bool{qaAccount: true},
	}
}

func (d *fakeDiscord) Identity(context.Context, string) (svc.DiscordIdentity, error) {
	d.identityCalls.Add(1)
	if d.identityErr != nil {
		return svc.DiscordIdentity{}, d.identityErr
	}
	return svc.DiscordIdentity{UserID: qaAccount, Username: qaUsername}, nil
}

func (d *fakeDiscord) Membership(_ context.Context, id string) (svc.DiscordMembership, error) {
	d.memberCalls.Add(1)
	if d.membershipErr != nil {
		d.membershipOutages.Add(1)
		return svc.DiscordMembership{}, d.membershipErr
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	return svc.DiscordMembership{InGuild: d.members[id], RoleIDs: append([]string(nil), d.roles[id]...)}, nil
}

// denyChannelRoles strips every channel grant while keeping guild membership,
// modelling a member with no Discord channel role (OD-04 empty grants).
func (d *fakeDiscord) denyChannelRoles() {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.roles[qaAccount] = nil
}
