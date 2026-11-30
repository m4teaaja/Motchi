package service

import (
	"context"
	"time"
)

type DiscordPhase uint8

const (
	DiscordUnbound DiscordPhase = iota
	DiscordBound
	DiscordStaged
	DiscordAvailable
	DiscordExchanging
	DiscordAwaitingApproval
	DiscordApproved
	DiscordIssuing
	DiscordTerminal
)

// DiscordClaim is private service state. Stores must exclude it from diagnostics.
// Epoch and MonoUntil belong to the service instance that issued the challenge.
type DiscordClaim struct {
	Challenge
	Epoch, Issuer, Audience                  string
	MonoUntil                                time.Duration
	PublicKey, PKCE, Start, Confirm, Browser [32]byte
	Phase                                    DiscordPhase
	Code                                     string
	Identity                                 DiscordIdentity
	Decision, Submission                     [32]byte
}

func (c *DiscordClaim) Terminate() {
	c.Phase = DiscordTerminal
	c.Code, c.Identity = "", DiscordIdentity{}
	c.Browser, c.Decision, c.Submission, c.Confirm = [32]byte{}, [32]byte{}, [32]byte{}, [32]byte{}
}

// Exactly one selector is populated. Browser and Start are SHA-256 digests.
type DiscordSelector struct {
	ID, State      string
	Browser, Start [32]byte
}

type DiscordAudit struct {
	At                        time.Time
	RequestID, Actor, Subject string
	Action, Outcome, Reason   string
}

type DiscordIssuance struct {
	At, AccessUntil, RefreshUntil time.Time
	PublicKey                     [32]byte
	HWIDDigest                    string
	AccessDigest, RefreshDigest   [32]byte
	Remember                      bool
	Cap                           int
	// Live must still hold at the atomic commit point. The transaction
	// also checks cancellation and acquires any account serialization first.
	Live func() bool
}

type DiscordTransaction interface {
	Audit(DiscordAudit) error
	// Issue stages account/device registration or rebind, predecessor retirement,
	// access issuance and optional refresh issuance for the approved account.
	// It also appends issuance and any registration/rebind audits. Check current
	// disable/revoke/key/HWID state under the same serialization boundary.
	Issue(DiscordIssuance, DiscordAudit) (deviceID string, err error)
}

// DiscordRepository is the V2 interactive transaction boundary. Create
// enforces unique IDs, states and start digests until the original cutoff,
// including terminal claims, and caps outstanding plus retained claims.
// Update serializes by claim regardless of selector, passes nil for a miss,
// and synchronously commits the row and transaction effects together on nil.
// A returned error must prove rollback. Never retry the callback implicitly.
// SQL must also serialize with account/device/session mutation and atomically
// persist audit records before reporting success. No provider I/O runs here.
// A recognized denial must use durable audit (or the contract's independent
// denial journal); after audit failure even terminal cleanup may not issue.
type DiscordRepository interface {
	CreateDiscord(context.Context, DiscordClaim, time.Time, time.Duration) error
	UpdateDiscord(context.Context, DiscordSelector, func(*DiscordClaim, DiscordTransaction) error) error
	InvalidateDiscord(context.Context, string) error
}
