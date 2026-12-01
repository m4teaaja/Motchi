package service

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"strings"
	"sync"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

// ReleaseInput describes one candidate in a single TUF graph. Assignment is
// authenticated as a regular target in the candidate's terminating delegation.
type ReleaseInput struct {
	Channel              Channel
	Name                 string
	TUF                  tuf.Bundle
	Assignment, Evidence []byte
	Open                 func(context.Context) (io.ReadCloser, error)
}

type verifiedRelease struct {
	identity             policy.TargetIdentity
	custom               policy.TargetCustom
	applicability        policy.Applicability
	roles                policy.RoleFloors
	expires              time.Time
	assignment, evidence string
}

type immutableBlob struct {
	data, sha string
}

func (b *immutableBlob) blob() InventoryBlob {
	return InventoryBlob{Size: int64(len(b.data)), SHA256: b.sha, bound: b,
		Open: func(ctx context.Context) (io.ReadCloser, error) {
			if ctx.Err() != nil {
				return nil, ErrUnavailable
			}
			return io.NopCloser(strings.NewReader(b.data)), nil
		}}
}

type boundTarget struct {
	bytes   *immutableBlob
	channel Channel
}

type signedSnapshot struct {
	owner    *SignedInventory
	expires  time.Time
	files    map[string]*immutableBlob
	targets  map[string]boundTarget
	releases map[Channel]verifiedRelease
}

// SignedInventory owns immutable copies for isolated QA. Only a single
// activation verifies at once. Requests pin snapshots by reference and never
// reopen the source path. Time supplies a qualified UTC upper bound.
type SignedInventory struct {
	guard      chan struct{}
	activation chan struct{}
	active     *signedSnapshot
	host       policy.Host
	root       policy.MetadataIdentity
	audit      AuditWriter
	now        func() time.Time
	last       time.Time
	floors     map[Channel]verifiedRelease
	maxOrdinal int64
}

func NewSignedInventory(host policy.Host, root policy.MetadataIdentity, now func() time.Time, audit AuditWriter) (*SignedInventory, error) {
	if host.Environment != policy.Local && host.Environment != policy.Test && host.Environment != policy.Staging ||
		!root.Valid(policy.MaxRootBytes) || now == nil || audit == nil || host.Profile != "standalone-dev-windows-x64" ||
		host.OSBuild < 22000 || host.OSBuild > 99999 || host.ABIMajor != 1 || host.ABIMinor < 0 || host.ABIMinor > 65535 {
		return nil, ErrInvalid
	}
	return &SignedInventory{activation: make(chan struct{}, 1), guard: make(chan struct{}, 1), host: host, root: root, audit: audit, now: now, floors: make(map[Channel]verifiedRelease)}, nil
}

// Activate audits the attempted activation. A new ordinal records a promotion
// in the same transaction as snapshot publication. An invalid or unauditable
// candidate leaves the previous snapshot in place.
func (i *SignedInventory) Activate(ctx context.Context, inputs []ReleaseInput) error {
	ctx, cancel := context.WithTimeout(ctx, 15*time.Second)
	defer cancel()
	select {
	case i.activation <- struct{}{}:
		defer func() { <-i.activation }()
	default:
		return ErrUnavailable
	}
	now := i.now().UTC()
	if now.IsZero() {
		return ErrUnavailable
	}
	candidate, err := i.prepare(ctx, now, inputs)
	id := RequestIDFromContext(ctx)
	if id == "" {
		id = requestID()
	}
	actor := policy.Digest([]byte("motchi.release.activation:" + i.root.SHA256))[:32]
	subject := policy.Digest([]byte("motchi.release.inventory:" + string(i.host.Environment) + ":" + i.root.SHA256))[:32]
	event := DiscordAudit{At: now, RequestID: id, Actor: actor, Subject: subject,
		Action: "release.activate", Outcome: "deny", Reason: "verification_failed"}
	if !i.lock(ctx) {
		if err := i.audit.PreserveDenialsContext(ctx, []DiscordAudit{event}); err != nil {
			return err
		}
		return ErrUnavailable
	}
	defer i.unlock()
	current := i.now().UTC()
	if err != nil || ctx.Err() != nil || current.Before(now) || current.Before(i.last) ||
		!candidate.expires.After(current) || !i.advances(candidate) {
		if auditErr := i.audit.Commit(ctx, []DiscordAudit{event}, func() {}, nil); auditErr != nil {
			return auditErr
		}
		return ErrUnavailable
	}
	event.Outcome, event.Reason = "allow", "verified_snapshot"
	for pos, channel := range []Channel{Stable, Beta, Dev} {
		if r, ok := candidate.releases[channel]; ok {
			if r.custom.Promotion > i.floors[channel].custom.Promotion {
				event.Reason = "signed_promotion"
			}
			event.Release[pos] = AuditRelease{Channel: channel, Ordinal: r.custom.Promotion, RoleVersion: r.roles.Channel.Version,
				TargetSHA256: r.identity.SHA256, SourceCommit: r.custom.SourceCommit, AssignmentSHA256: r.assignment,
				EvidenceSHA256: r.evidence, RoleSHA256: r.roles.Channel.SHA256}
		}
	}
	return i.audit.Commit(ctx, []DiscordAudit{event}, func() {
		i.active, i.last = candidate, current
		for ch, r := range candidate.releases {
			i.floors[ch] = r
			i.maxOrdinal = max(i.maxOrdinal, r.custom.Promotion)
		}
	}, nil)
}

func (i *SignedInventory) prepare(ctx context.Context, now time.Time, inputs []ReleaseInput) (*signedSnapshot, error) {
	if len(inputs) == 0 || len(inputs) > 3 {
		return nil, ErrUnavailable
	}
	s := &signedSnapshot{owner: i, files: make(map[string]*immutableBlob), targets: make(map[string]boundTarget), releases: make(map[Channel]verifiedRelease)}
	var shared policy.RoleFloors
	var total int64
	channels := make(map[Channel]bool, len(inputs))
	ordinals := make(map[int64]bool, len(inputs))
	for _, in := range inputs {
		if channels[in.Channel] || ctx.Err() != nil || !targetName.MatchString(in.Name) || len(in.Assignment) > maxAssignment || len(in.Evidence) > maxEvidence {
			return nil, ErrUnavailable
		}
		channels[in.Channel] = true
		if !boundedBundle(in.TUF) {
			return nil, ErrUnavailable
		}
		b := tuf.Bundle{Root: bytes.Clone(in.TUF.Root), Timestamp: bytes.Clone(in.TUF.Timestamp), Snapshot: bytes.Clone(in.TUF.Snapshot),
			Targets: bytes.Clone(in.TUF.Targets), Channel: bytes.Clone(in.TUF.Channel)}
		host := i.host
		host.Channel = policy.Channel(in.Channel)
		v, err := tuf.VerifyApplicable(i.root, b, host, in.Name, now)
		if err != nil || host.ABIMinor > v.Custom.RuntimeABI.MaxMinor {
			return nil, ErrUnavailable
		}
		if ordinals[v.Custom.Promotion] {
			return nil, ErrUnavailable
		}
		ordinals[v.Custom.Promotion] = true
		if shared.Root.Version == 0 {
			shared = v.Roles
		} else if shared.Root != v.Roles.Root || shared.Timestamp != v.Roles.Timestamp || shared.Snapshot != v.Roles.Snapshot || shared.Targets != v.Roles.Targets {
			return nil, ErrUnavailable
		}
		role, err := metadata.Targets().FromBytes(b.Channel)
		if err != nil {
			return nil, ErrUnavailable
		}
		assignment := bytes.Clone(in.Assignment)
		evidence := bytes.Clone(in.Evidence)
		assignmentPath := string(in.Channel) + "/" + in.Name + ".assignment.json"
		descriptor := role.Signed.Targets[assignmentPath]
		if descriptor == nil || descriptor.Length != int64(len(assignment)) || len(descriptor.Hashes["sha256"]) != 32 ||
			descriptor.VerifyLengthHashes(assignment) != nil || v.Applicability.AssignmentTarget.Name != assignmentPath ||
			v.Applicability.AssignmentTarget.Length != int64(len(assignment)) ||
			v.Applicability.AssignmentTarget.SHA256 != policy.Digest(assignment) {
			return nil, ErrUnavailable
		}
		release := verifiedRelease{identity: v.Identity, custom: v.Custom, applicability: v.Applicability,
			roles: v.Roles, expires: v.Expires, assignment: policy.Digest(assignment)}
		tag, digest, ok := verifyAssignment(assignment, release)
		if !ok || digest != v.Applicability.EvidenceSHA256 || !verifyEvidence(evidence, release, tag, digest) {
			return nil, ErrUnavailable
		}
		release.evidence = digest
		bound := s.targets[in.Name]
		if bound.bytes == nil && total+v.Identity.Length > maxTarget {
			return nil, ErrUnavailable
		}
		payload, err := readActivationBytes(ctx, in.Open, v.Identity.Length)
		if err != nil || v.VerifyBytes(string(in.Channel)+"/"+in.Name, payload) != nil {
			return nil, ErrUnavailable
		}
		if bound.bytes == nil {
			total += v.Identity.Length
			bound = boundTarget{&immutableBlob{string(payload), v.Identity.SHA256}, in.Channel}
		} else if bound.bytes.data != string(payload) {
			return nil, ErrUnavailable
		} else if channelRank(in.Channel) < channelRank(bound.channel) {
			// The retained URL names content only. Select the broadest
			// independently signed grant for identical bytes.
			bound.channel = in.Channel
		}
		s.targets[in.Name], s.releases[in.Channel] = bound, release
		if s.expires.IsZero() || v.Expires.Before(s.expires) {
			s.expires = v.Expires
		}
		for _, item := range []struct {
			role string
			id   policy.MetadataIdentity
			raw  []byte
		}{
			{"root", v.Roles.Root, b.Root}, {"timestamp", v.Roles.Timestamp, b.Timestamp}, {"snapshot", v.Roles.Snapshot, b.Snapshot},
			{"targets", v.Roles.Targets, b.Targets}, {string(in.Channel), v.Roles.Channel, b.Channel},
		} {
			key := fmt.Sprintf("%d.%s.json", item.id.Version, item.role)
			if item.role == "timestamp" {
				key = "timestamp.json"
			}
			if !metadataName.MatchString(key) {
				return nil, ErrUnavailable
			}
			s.files[key] = &immutableBlob{string(item.raw), item.id.SHA256}
		}
	}
	return s, nil
}

func channelRank(c Channel) int {
	switch c {
	case Stable:
		return 0
	case Beta:
		return 1
	default:
		return 2
	}
}

func boundedBundle(b tuf.Bundle) bool {
	for _, raw := range [][]byte{b.Root, b.Timestamp, b.Snapshot, b.Targets, b.Channel} {
		if len(raw) < 1 || len(raw) > maxMetadata {
			return false
		}
	}
	return true
}

func readActivationBytes(ctx context.Context, open func(context.Context) (io.ReadCloser, error), length int64) ([]byte, error) {
	if open == nil || ctx.Err() != nil {
		return nil, ErrUnavailable
	}
	r, err := open(ctx)
	if err != nil || r == nil {
		return nil, ErrUnavailable
	}
	var once sync.Once
	closeReader := func() { once.Do(func() { _ = r.Close() }) }
	stop := context.AfterFunc(ctx, closeReader)
	defer func() { stop(); closeReader() }()
	// Read the signed length plus one byte to detect oversized objects.
	raw, err := io.ReadAll(io.LimitReader(contextReader{ctx, r}, length+1))
	if err != nil || int64(len(raw)) != length || ctx.Err() != nil {
		return nil, ErrUnavailable
	}
	return raw, nil
}

func (i *SignedInventory) advances(candidate *signedSnapshot) bool {
	advances := func(n, o policy.MetadataIdentity) bool { return n.Version > o.Version || n == o }
	for ch, r := range candidate.releases {
		n := r.roles
		for _, old := range i.floors {
			o := old.roles
			if !advances(n.Root, o.Root) || !advances(n.Timestamp, o.Timestamp) || !advances(n.Snapshot, o.Snapshot) || !advances(n.Targets, o.Targets) {
				return false
			}
		}
		o := i.floors[ch]
		if !advances(n.Channel, o.roles.Channel) || r.custom.Promotion < o.custom.Promotion ||
			r.custom.Promotion == o.custom.Promotion &&
				(r.identity != o.identity || r.custom.SourceCommit != o.custom.SourceCommit || r.evidence != o.evidence ||
					r.assignment != o.assignment || r.roles.Channel != o.roles.Channel ||
					r.applicability.Expires != o.applicability.Expires) ||
			r.custom.Promotion > o.custom.Promotion &&
				(r.custom.Promotion <= i.maxOrdinal || r.roles.Channel.Version <= o.roles.Channel.Version) {
			return false
		}
	}
	return true
}

func (i *SignedInventory) lock(ctx context.Context) bool {
	select {
	case i.guard <- struct{}{}:
		return true
	case <-ctx.Done():
		return false
	}
}

func (i *SignedInventory) unlock() { <-i.guard }

func (i *SignedInventory) Snapshot(ctx context.Context) (InventorySnapshot, error) {
	if !i.lock(ctx) {
		return nil, ErrUnavailable
	}
	defer i.unlock()
	if i.active == nil || !i.active.live(ctx) {
		return nil, ErrUnavailable
	}
	return i.active, nil
}

func (s *signedSnapshot) live(ctx context.Context) bool {
	now := s.owner.now()
	if ctx.Err() != nil || now.Before(s.owner.last) {
		return false
	}
	s.owner.last = now
	return s.expires.After(now) && !s.owner.audit.AdmissionClosed()
}

// applicable rechecks expiry, clock continuity and admission openness while the
// owner guard is already held (WithActive), immediately before a response-start
// commitment. Activate serializes on the same guard, so the active pointer
// cannot change between WithActive and this recheck.
func (s *signedSnapshot) applicable(ctx context.Context) bool {
	return s.live(ctx)
}

func (s *signedSnapshot) WithActive(ctx context.Context, commit func() error) error {
	if !s.owner.lock(ctx) {
		return ErrUnavailable
	}
	defer s.owner.unlock()
	if s.owner.active != s || !s.live(ctx) {
		return ErrUnavailable
	}
	return commit()
}

func (s *signedSnapshot) Metadata(ctx context.Context, name string) (InventoryBlob, error) {
	b := s.files[name]
	if ctx.Err() != nil {
		return InventoryBlob{}, ErrUnavailable
	}
	if b == nil {
		return InventoryBlob{}, ErrNotFound
	}
	return b.blob(), nil
}

func (s *signedSnapshot) Target(ctx context.Context, name string) (InventoryBlob, Channel, error) {
	t := s.targets[name]
	if ctx.Err() != nil {
		return InventoryBlob{}, "", ErrUnavailable
	}
	if t.bytes == nil {
		return InventoryBlob{}, "", ErrNotFound
	}
	return t.bytes.blob(), t.channel, nil
}
