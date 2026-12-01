package service

import (
	"context"
	"io"
	"time"
)

type Channel string

const (
	Stable Channel = "stable"
	Beta   Channel = "beta"
	Dev    Channel = "dev"
)

type Account struct {
	ID        string
	DiscordID string
	Disabled  bool
	Epoch     int64
}
type Device struct {
	ID               string
	AccountID        string
	PublicKey        []byte
	HWIDSignal       string
	HWIDResetPending bool
	Revoked          bool
	RegisteredAt     time.Time
}
type Session struct {
	Digest    []byte
	AccountID string
	DeviceID  string
	Epoch     int64
	ExpiresAt time.Time
	Revoked   bool
}
type Refresh struct {
	Digest     []byte
	AccountID  string
	DeviceID   string
	ExpiresAt  time.Time
	Revoked    bool
	Generation int64
}
type Challenge struct {
	ID        string
	Nonce     []byte
	State     string
	ExpiresAt time.Time
}
type DeviceView struct {
	ID             string    `json:"id"`
	HWIDRegistered bool      `json:"hwidRegistered"`
	Revoked        bool      `json:"revoked"`
	RegisteredAt   time.Time `json:"registeredAt"`
}
type AuthResult struct {
	AccessToken  string    `json:"accessToken"`
	RefreshToken string    `json:"refreshToken,omitempty"`
	Account      string    `json:"account"`
	Device       string    `json:"device"`
	Entitlements []Channel `json:"entitlements"`
	ExpiresAt    time.Time `json:"expiresAt"`
}
type InventoryBlob struct {
	bound  *immutableBlob
	Size   int64
	SHA256 string
	// Open honors cancellation. The reader's Close must be safe during Read
	// and promptly unblock it. The handler owns and closes the reader.
	Open func(context.Context) (io.ReadCloser, error)
}
type Inventory interface {
	Snapshot(context.Context) (InventorySnapshot, error)
}

// InventorySnapshot binds every lookup to one immutable inventory. WithActive
// runs commit synchronously only while this snapshot is current. Implementations
// honor cancellation when acquiring the guard and do not hold it while streaming.
type InventorySnapshot interface {
	Metadata(context.Context, string) (InventoryBlob, error)
	Target(context.Context, string) (InventoryBlob, Channel, error)
	WithActive(context.Context, func() error) error
}
type Readiness interface{ Ready(context.Context) bool }

type Repository interface {
	CreateChallenge(context.Context, Challenge) error
	ConsumeChallenge(context.Context, string, time.Time) (Challenge, error)
	AccountByDiscord(context.Context, string) (Account, error)
	CreateAccount(context.Context, string) (Account, error)
	DeviceByAccount(context.Context, string) (Device, error)
	RegisterDevice(context.Context, Device) error
	Session(context.Context, []byte) (Session, Account, Device, error)
	Issue(context.Context, Session, *Refresh, []byte, int) error
	RevokeSession(context.Context, []byte) error
	Refresh(context.Context, []byte) (Refresh, Account, Device, error)
	ListDevices(context.Context, string) ([]Device, error)
	ResetHWID(context.Context, string, string, string, uint64, SupportDecision, []byte) error
	BindHWID(context.Context, Device, int64) error
	RevokeDevice(context.Context, string, string, string) error
	DisableAccount(context.Context, string, string, string) error
}
type DiscordIdentity struct{ UserID, Username string }
type DiscordMembership struct {
	InGuild bool
	RoleIDs []string
}
type DiscordClient interface {
	// Both calls must stop on context cancellation, including response reads.
	ExchangeAuthorizationCode(context.Context, string, string) (DiscordIdentity, error)
	Membership(context.Context, string) (DiscordMembership, error)
}
type RoleIDs struct{ Customer, BetaTester, Developer, Admin string }

func (r RoleIDs) Channels(roleIDs []string) []Channel {
	set := map[string]bool{}
	for _, id := range roleIDs {
		set[id] = true
	}
	if set[r.Developer] || set[r.Admin] {
		return []Channel{Stable, Beta, Dev}
	}
	if set[r.BetaTester] {
		return []Channel{Stable, Beta}
	}
	if set[r.Customer] {
		return []Channel{Stable}
	}
	return nil
}
