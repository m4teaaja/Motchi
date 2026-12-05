package service

import "context"

const v2Guild uint8 = 1 << 3
const v2Admin uint8 = 1 << 4

type v2Grant struct {
	epoch    string
	revision uint64
	mask     uint8
}

func (g v2Grant) channels() []Channel {
	channels := make([]Channel, 0, 3)
	for i, channel := range []Channel{Stable, Beta, Dev} {
		if g.mask&(1<<i) != 0 {
			channels = append(channels, channel)
		}
	}
	return channels
}

func (f *DiscordV2) membership(ctx context.Context, account string) (v2Grant, error) {
	g := v2Grant{epoch: f.epoch, revision: f.observation.Add(1)}
	memberCtx, cancel := context.WithTimeout(ctx, providerBudget)
	defer cancel()
	m, err := f.rest.Membership(memberCtx, account)
	// A late non-member answer is definitive; only a late grant is dropped.
	if memberCtx.Err() != nil && err == nil && m.InGuild {
		return g, ErrUnavailable
	}
	if err != nil {
		return g, err
	}
	cfg := f.provider.config
	roles := RoleIDs{cfg.DiscordRoleCustomer, cfg.DiscordRoleBetaTester, cfg.DiscordRoleDeveloper, cfg.DiscordRoleAdmin}
	if m.InGuild {
		g.mask = v2Guild
		for _, channel := range roles.Channels(m.RoleIDs) {
			switch channel {
			case Stable:
				g.mask |= 1
			case Beta:
				g.mask |= 2
			case Dev:
				g.mask |= 4
			}
		}
		if containsRole(m.RoleIDs, roles.Admin) {
			g.mask |= v2Admin
		}
	}
	return g, nil
}

// Older in-flight observations cannot replace newer accepted observations.
// A changed observation is persisted and audited before authorization proceeds.
func (g v2Grant) observe(ctx context.Context, tx V2Transaction, a *V2Account, now V2Time, key []byte) error {
	if a.GrantEpoch == g.epoch && a.GrantRevision > g.revision {
		return ErrUnavailable
	}
	if a.GrantRevision != 0 && a.GrantMask != g.mask {
		event := v2Audit(ctx, now, key, a.DiscordID, a.DiscordID, "entitlement.change", "observe", "membership_or_roles")
		if err := tx.Audit(event); err != nil {
			return err
		}
	}
	a.GrantEpoch, a.GrantRevision, a.GrantMask = g.epoch, g.revision, g.mask
	return nil
}

func (g v2Grant) permits(channel *Channel, admin bool) bool {
	return g.mask&v2Guild != 0 && (!admin || g.mask&v2Admin != 0) &&
		(channel == nil || hasChannel(g.channels(), *channel))
}
