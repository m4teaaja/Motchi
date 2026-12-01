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
	Epoch, Issuer, Audience, Operation       string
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
	Release                   [3]AuditRelease
	// Decision is an opaque reference to a verified support decision, present
	// only for privileged actions that required one (e.g. an HWID reset). It
	// never carries a free-form reason or any provider PII. It is omitted from
	// the canonical record encoding when absent so records written before the
	// field existed keep their original hash.
	Decision string `json:"Decision,omitempty"`
}

type DiscordTransaction interface{ V2Transaction }

// DiscordRepository is the V2 interactive transaction boundary. Create
// enforces unique IDs, states and start digests until the original cutoff,
// including terminal claims, and caps outstanding plus retained claims.
// Update serializes by claim regardless of selector, passes nil for a miss,
// and synchronously commits the row and transaction effects together on nil.
// A returned error must prove rollback. Never retry the callback implicitly.
// SQL must also serialize with account/device/session mutation and atomically
// persist audit records before reporting success. No provider I/O runs here.
// A fenced repository rejects mandatory decisions until verified reconciliation.
// A recognized denial must use durable audit (or the contract's independent
// denial journal); after audit failure even terminal cleanup may not issue.
type DiscordRepository interface {
	CreateDiscord(context.Context, DiscordClaim, time.Time, time.Duration) error
	UpdateDiscord(context.Context, DiscordSelector, func(*DiscordClaim, DiscordTransaction) error) error
	InvalidateDiscord(context.Context, string) error
}
