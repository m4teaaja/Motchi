// Package repository authors isolated Motchi TUF repositories with the
// existing Runtime V1 target, assignment companion, and evidence contracts.
// It contains no production keys, network access, service routes, or publishing
// transport. Production key custody and approval remain with the release
// operator and their vetted signing controls.
package repository

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
	"github.com/theupdateframework/go-tuf/v2/metadata/trustedmetadata"
)

const (
	maxAssignmentBytes = 8192
	maxEvidenceBytes   = 65536
)

var sourceCommitPattern = regexp.MustCompile(`^[0-9a-f]{40}$`)
var sourceDigestPattern = regexp.MustCompile(`^[0-9a-f]{64}$`)
var evidenceRefPattern = regexp.MustCompile(`^refs/(heads|pull|tags)/[A-Za-z0-9._/-]{1,180}$`)
var evidenceNamePattern = regexp.MustCompile(`^[A-Za-z0-9._-]{1,128}$`)
var evidenceCheckPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,62}$`)
var evidenceVersionPattern = regexp.MustCompile(`^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$`)

var (
	ErrInvalid    = errors.New("invalid release authoring input")
	ErrExpired    = errors.New("release authoring input expired")
	ErrRollback   = errors.New("release authoring rollback")
	ErrApproval   = errors.New("channel approval is missing or invalid")
	ErrSigner     = errors.New("release role signer does not meet TUF policy")
	ErrImmutable  = errors.New("repository output already exists")
	ErrRepository = errors.New("invalid signed repository export")
)

// KeySet lists the role-specific private signers. Root, timestamp, snapshot,
// and top-level targets signers must match the corresponding trusted-root
// roles. The stable, beta, and dev sets become keys in the existing terminating
// channel delegations. A Signer may be backed by an HSM or KMS.
type KeySet map[string][]signature.Signer

type Versions struct {
	Timestamp int64 `json:"timestamp"`
	Snapshot  int64 `json:"snapshot"`
	Targets   int64 `json:"targets"`
}

type ChannelRequest struct {
	Channel                policy.Channel
	RoleVersion            int64
	PromotionOrdinal       int64
	ApplicabilityExpiresAt time.Time
}

// Request describes exact candidate bytes and signed metadata inputs. The
// caller supplies evidence from the CI run plus exact-artifact Q01/Q12 checks;
// this package hashes and binds those bytes without manufacturing evidence.
type Request struct {
	Environment    policy.Environment
	Artifact       []byte
	LogicalName    string
	DisplayVersion string
	SourceCommit   string
	RuntimeABI     policy.RuntimeABI
	Profiles       []string
	MinOSBuild     int
	Expires        time.Time
	Versions       Versions
	Evidence       []byte
	Channels       []ChannelRequest
	Previous       *Export
}

type ApprovalRequest struct {
	Channel        policy.Channel
	Environment    policy.Environment
	TargetSHA256   string
	TargetLength   int64
	EvidenceSHA256 string
	Ordinal        int64
}

type Approval struct {
	Role      string `json:"role"`
	Reference string `json:"reference"`
}

// ApprovalGate is the owner/release-operator boundary. It receives the exact
// bytes and ordinal being assigned. Dev publishing uses a separate eligible
// automation gate. Beta and Stable require this gate to return an owner
// approval; user-supplied role strings are never accepted as authorization.
type ApprovalGate interface {
	Approve(context.Context, ApprovalRequest) (Approval, error)
}

type Author struct {
	Root      []byte
	Keys      KeySet
	Threshold map[string]int
	Now       func() time.Time
	Approver  ApprovalGate
}

type TargetRecord struct {
	Name   string `json:"name"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

type FileRecord struct {
	Path   string `json:"path"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

type MetadataPaths struct {
	Root      string `json:"root"`
	Timestamp string `json:"timestamp"`
	Snapshot  string `json:"snapshot"`
	Targets   string `json:"targets"`
	Channel   string `json:"channel"`
}

type ChannelRecord struct {
	Channel          policy.Channel `json:"channel"`
	RoleVersion      int64          `json:"roleVersion"`
	PromotionOrdinal int64          `json:"promotionOrdinal"`
	Target           FileRecord     `json:"target"`
	Assignment       FileRecord     `json:"assignment"`
	Evidence         FileRecord     `json:"evidence"`
	ChannelMetadata  FileRecord     `json:"channelMetadata"`
	Metadata         MetadataPaths  `json:"metadata"`
}

// Index is the deterministic, on-disk QA adapter input. S07 can map each
// channel row directly to service.ReleaseInput after checking these exact
// paths and hashes. The service remains the verifier and activation owner.
type Index struct {
	Schema      int                `json:"schema"`
	Kind        string             `json:"kind"`
	Environment policy.Environment `json:"environment"`
	AuthoredAt  time.Time          `json:"authoredAt"`
	Profile     string             `json:"profile"`
	OSBuild     int                `json:"osBuild"`
	ABIMajor    int                `json:"abiMajor"`
	ABIMinor    int                `json:"abiMinor"`
	Versions    Versions           `json:"versions"`
	Root        FileRecord         `json:"root"`
	Timestamp   FileRecord         `json:"timestamp"`
	Snapshot    FileRecord         `json:"snapshot"`
	Targets     FileRecord         `json:"targets"`
	Channels    []ChannelRecord    `json:"channels"`
}

type Package struct {
	Channel    policy.Channel
	Name       string
	Bundle     tuf.Bundle
	Assignment []byte
	Evidence   []byte
	Target     []byte
}

type Export struct {
	Index Index
	Files map[string][]byte
}

type assignmentRecord struct {
	Schema           int          `json:"schema"`
	Kind             string       `json:"kind"`
	Environment      string       `json:"environment"`
	Channel          string       `json:"channel"`
	Target           TargetRecord `json:"target"`
	PromotionOrdinal int64        `json:"promotionOrdinal"`
	SourceCommit     string       `json:"sourceCommit"`
	Tag              *string      `json:"tag"`
	EvidenceSHA256   string       `json:"evidenceSha256"`
	Approvals        []Approval   `json:"approvals"`
	SignedRole       signedRole   `json:"signedRole"`
}

type signedRole struct {
	Role    string `json:"role"`
	Version int64  `json:"version"`
}

type evidenceSource struct {
	Repository string          `json:"repository"`
	Commit     string          `json:"commit"`
	Ref        string          `json:"ref"`
	Tag        json.RawMessage `json:"tag"`
}

type evidenceTag struct {
	Name   string `json:"name"`
	Object string `json:"object"`
}

type evidenceArtifact struct {
	Name     string `json:"name"`
	Kind     string `json:"kind"`
	Platform string `json:"platform"`
	SHA256   string `json:"sha256"`
	Length   int64  `json:"length"`
}

type evidenceCheck struct {
	Name       string `json:"name"`
	Conclusion string `json:"conclusion"`
}
type evidenceTest struct {
	ID             string          `json:"id"`
	Scope          string          `json:"scope"`
	Result         string          `json:"result"`
	ArtifactSHA256 json.RawMessage `json:"artifactSha256"`
	Evidence       string          `json:"evidence"`
}

type completeEvidence struct {
	Schema int    `json:"schema"`
	Kind   string `json:"kind"`
	Source struct {
		Repository string          `json:"repository"`
		Commit     string          `json:"commit"`
		Ref        string          `json:"ref"`
		Tag        json.RawMessage `json:"tag"`
	} `json:"source"`
	Build struct {
		ToolchainLockSHA256 string   `json:"toolchainLockSha256"`
		MatchesLock         bool     `json:"matchesLock"`
		Invocations         []string `json:"invocations"`
	} `json:"build"`
	Artifacts []evidenceArtifact `json:"artifacts"`
	CI        struct {
		Provider   string          `json:"provider"`
		Workflow   string          `json:"workflow"`
		RunID      int64           `json:"runId"`
		RunAttempt int             `json:"runAttempt"`
		Event      string          `json:"event"`
		Checks     []evidenceCheck `json:"checks"`
		Gate       struct {
			Name       string `json:"name"`
			Conclusion string `json:"conclusion"`
		} `json:"gate"`
	} `json:"ci"`
	Tests             []evidenceTest  `json:"tests"`
	ChannelAssignment json.RawMessage `json:"channelAssignment"`
}

func (a *Author) Create(ctx context.Context, req Request) (*Export, error) {
	if a == nil || a.Now == nil || len(a.Root) == 0 ||
		req.Environment != policy.Local && req.Environment != policy.Test ||
		len(req.Artifact) == 0 || len(req.Artifact) > policy.MaxArtifactBytes ||
		!validLogicalName(req.LogicalName) || !sourceCommitPattern.MatchString(req.SourceCommit) ||
		len(req.Evidence) == 0 || len(req.Evidence) > maxEvidenceBytes ||
		len(req.Channels) == 0 || len(req.Channels) > 3 || !validTargetDescription(req) {
		return nil, ErrInvalid
	}
	now := a.Now().UTC().Truncate(time.Second)
	if now.IsZero() || !req.Expires.After(now) || req.Expires.Nanosecond() != 0 {
		return nil, ErrExpired
	}
	root, err := metadata.Root().FromBytes(a.Root)
	if err != nil || !root.Signed.Expires.After(now) || !validRootLayout(&root.Signed) {
		return nil, ErrRepository
	}
	client, err := trustedmetadata.New(a.Root)
	if err != nil {
		return nil, ErrRepository
	}
	if err := a.validateTopSigners(&root.Signed); err != nil {
		return nil, err
	}
	if err := a.validateChannelSigners(); err != nil {
		return nil, err
	}
	if err := validateEvidenceSummary(req); err != nil {
		return nil, err
	}
	if req.Previous != nil {
		if err := a.validatePrevious(req.Previous, root.Signed.Version, now); err != nil {
			return nil, err
		}
	}

	targetDigest := policy.Digest(req.Artifact)
	targetName := targetDigest + "." + req.LogicalName
	targetID := policy.TargetIdentity{Name: targetName, SHA256: targetDigest, Length: int64(len(req.Artifact))}
	evidenceDigest := policy.Digest(req.Evidence)
	requests := slices.Clone(req.Channels)
	slices.SortFunc(requests, func(a, b ChannelRequest) int { return strings.Compare(string(a.Channel), string(b.Channel)) })
	seenChannels, seenOrdinals := map[policy.Channel]bool{}, map[int64]bool{}
	previousOrdinals := map[int64]bool{}
	if req.Previous != nil {
		for _, row := range req.Previous.Index.Channels {
			seenOrdinals[row.PromotionOrdinal] = true
			previousOrdinals[row.PromotionOrdinal] = true
		}
	}
	for _, ch := range requests {
		if !validChannelRequest(ch, now) || seenChannels[ch.Channel] {
			return nil, ErrInvalid
		}
		if seenOrdinals[ch.PromotionOrdinal] {
			if previousOrdinals[ch.PromotionOrdinal] {
				return nil, ErrRollback
			}
			return nil, ErrInvalid
		}
		seenChannels[ch.Channel], seenOrdinals[ch.PromotionOrdinal] = true, true
		if req.Previous != nil {
			if ch.PromotionOrdinal <= maxOrdinal(req.Previous.Index.Channels) ||
				ch.RoleVersion <= previousChannelVersion(req.Previous.Index.Channels, ch.Channel) {
				return nil, ErrRollback
			}
		}
	}
	if req.Previous != nil && (req.Versions.Timestamp <= req.Previous.Index.Versions.Timestamp ||
		req.Versions.Snapshot <= req.Previous.Index.Versions.Snapshot ||
		req.Versions.Targets <= req.Previous.Index.Versions.Targets) {
		return nil, ErrRollback
	}
	if req.Previous == nil && (req.Versions.Timestamp < 1 || req.Versions.Snapshot < 1 || req.Versions.Targets < 1) {
		return nil, ErrInvalid
	}

	files := map[string][]byte{"root.json": slices.Clone(a.Root)}
	channelMeta := make(map[policy.Channel][]byte, len(requests))
	channelRecords := make([]ChannelRecord, 0, len(requests))
	topTargets := metadata.Targets(req.Expires)
	topTargets.Signed.Version = req.Versions.Targets
	topTargets.Signed.Delegations = &metadata.Delegations{Keys: make(map[string]*metadata.Key)}
	usedIDs := make(map[string]string)
	for _, role := range []string{metadata.ROOT, metadata.TIMESTAMP, metadata.SNAPSHOT, metadata.TARGETS} {
		for _, signer := range a.Keys[role] {
			id, _, e := signerKey(signer)
			if e != nil {
				return nil, ErrSigner
			}
			usedIDs[id] = role
		}
	}
	for _, channel := range []string{"stable", "beta", "dev"} {
		roleIDs := make([]string, 0, len(a.Keys[channel]))
		for _, signer := range a.Keys[channel] {
			id, key, e := signerKey(signer)
			if e != nil || usedIDs[id] != "" {
				return nil, ErrSigner
			}
			usedIDs[id] = channel
			roleIDs = append(roleIDs, id)
			topTargets.Signed.Delegations.Keys[id] = key
		}
		threshold := a.Threshold[channel]
		if threshold < 1 || threshold > len(roleIDs) {
			return nil, ErrSigner
		}
		topTargets.Signed.Delegations.Roles = append(topTargets.Signed.Delegations.Roles, metadata.DelegatedRole{
			Name: channel, KeyIDs: roleIDs, Threshold: threshold, Terminating: true, Paths: []string{channel + "/*"},
		})
	}
	for _, ch := range requests {
		threshold := a.Threshold[string(ch.Channel)]
		custom := policy.TargetCustom{Schema: 1, Environment: req.Environment, Product: "motchi",
			ArtifactKind: "standalone-runtime-exe", DisplayVersion: req.DisplayVersion, Platform: "windows-x64",
			RuntimeABI: req.RuntimeABI, Profiles: slices.Clone(req.Profiles), Compatibility: policy.Compatibility{MinOSBuild: req.MinOSBuild},
			Channel: ch.Channel, Promotion: ch.PromotionOrdinal, SourceCommit: req.SourceCommit}
		targetRaw, e := json.Marshal(map[string]policy.TargetCustom{"motchi": custom})
		if e != nil {
			return nil, ErrInvalid
		}
		targetEntry, e := metadata.TargetFile().FromBytes(string(ch.Channel)+"/"+targetName, req.Artifact, "sha256")
		if e != nil {
			return nil, ErrInvalid
		}
		targetCustom := json.RawMessage(targetRaw)
		targetEntry.Custom = &targetCustom
		assignmentPath := string(ch.Channel) + "/" + targetName + ".assignment.json"
		assignmentFilePath := "assignments/" + assignmentPath
		assignment, e := a.assignment(ctx, req, ch, targetID, evidenceDigest)
		if e != nil {
			return nil, e
		}
		if len(assignment) > maxAssignmentBytes {
			return nil, ErrInvalid
		}
		assignmentTarget, e := metadata.TargetFile().FromBytes(assignmentPath, assignment, "sha256")
		if e != nil {
			return nil, ErrInvalid
		}
		assignmentID := policy.AssignmentTargetIdentity{Name: assignmentPath, SHA256: policy.Digest(assignment), Length: int64(len(assignment))}
		descriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
			Environment: req.Environment, Channel: ch.Channel, AssignmentTarget: assignmentID, Target: targetID,
			PromotionOrdinal: ch.PromotionOrdinal, SourceCommit: req.SourceCommit, EvidenceSHA256: evidenceDigest,
			SignedRole:             policy.SignedRole{Role: ch.Channel, Version: ch.RoleVersion},
			ApplicabilityExpiresAt: ch.ApplicabilityExpiresAt.UTC().Format("2006-01-02T15:04:05Z")}
		descriptorRaw, e := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": descriptor})
		if e != nil {
			return nil, ErrInvalid
		}
		descriptorCustom := json.RawMessage(descriptorRaw)
		assignmentTarget.Custom = &descriptorCustom
		channelTargets := metadata.Targets(req.Expires)
		channelTargets.Signed.Version = ch.RoleVersion
		channelTargets.Signed.Targets[string(ch.Channel)+"/"+targetName] = targetEntry
		channelTargets.Signed.Targets[assignmentPath] = assignmentTarget
		if err := signRole(channelTargets, a.Keys[string(ch.Channel)], threshold); err != nil {
			return nil, err
		}
		channelRaw, e := channelTargets.ToBytes(false)
		if e != nil {
			return nil, ErrInvalid
		}
		channelMeta[ch.Channel] = channelRaw
		targetRecord := FileRecord{Path: "targets/" + targetName, SHA256: targetDigest, Length: int64(len(req.Artifact))}
		assignmentRecord := FileRecord{Path: assignmentFilePath, SHA256: assignmentID.SHA256, Length: assignmentID.Length}
		evidenceRecord := FileRecord{Path: "evidence/" + evidenceDigest + ".json", SHA256: evidenceDigest, Length: int64(len(req.Evidence))}
		channelPath := fmt.Sprintf("metadata/%d.%s.json", ch.RoleVersion, ch.Channel)
		files[channelPath] = channelRaw
		files[targetRecord.Path] = slices.Clone(req.Artifact)
		files[assignmentRecord.Path] = assignment
		files[evidenceRecord.Path] = slices.Clone(req.Evidence)
		channelRecords = append(channelRecords, ChannelRecord{Channel: ch.Channel, RoleVersion: ch.RoleVersion,
			PromotionOrdinal: ch.PromotionOrdinal, Target: targetRecord, Assignment: assignmentRecord, Evidence: evidenceRecord,
			ChannelMetadata: fileRecord(channelPath, channelRaw),
			Metadata:        MetadataPaths{Root: "root.json", Channel: channelPath}})
	}

	if err := signRole(topTargets, a.Keys[metadata.TARGETS], root.Signed.Roles[metadata.TARGETS].Threshold); err != nil {
		return nil, err
	}
	topRaw, err := topTargets.ToBytes(false)
	if err != nil {
		return nil, ErrInvalid
	}
	topPath := fmt.Sprintf("metadata/%d.targets.json", req.Versions.Targets)
	files[topPath] = topRaw

	snapshot := metadata.Snapshot(req.Expires)
	snapshot.Signed.Version = req.Versions.Snapshot
	for _, row := range channelRecords {
		channel := policy.Channel(row.Channel)
		raw := channelMeta[channel]
		snapshot.Signed.Meta[string(channel)+".json"] = metaLink(row.RoleVersion, raw)
	}
	snapshot.Signed.Meta["targets.json"] = metaLink(req.Versions.Targets, topRaw)
	if err := signRole(snapshot, a.Keys[metadata.SNAPSHOT], root.Signed.Roles[metadata.SNAPSHOT].Threshold); err != nil {
		return nil, err
	}
	snapshotRaw, err := snapshot.ToBytes(false)
	if err != nil {
		return nil, ErrInvalid
	}
	snapshotPath := fmt.Sprintf("metadata/%d.snapshot.json", req.Versions.Snapshot)
	files[snapshotPath] = snapshotRaw

	timestamp := metadata.Timestamp(req.Expires)
	timestamp.Signed.Version = req.Versions.Timestamp
	timestamp.Signed.Meta["snapshot.json"] = metaLink(req.Versions.Snapshot, snapshotRaw)
	if err := signRole(timestamp, a.Keys[metadata.TIMESTAMP], root.Signed.Roles[metadata.TIMESTAMP].Threshold); err != nil {
		return nil, err
	}
	timestampRaw, err := timestamp.ToBytes(false)
	if err != nil {
		return nil, ErrInvalid
	}
	timestampPath := "metadata/timestamp.json"
	files[timestampPath] = timestampRaw

	for i := range channelRecords {
		channelRecords[i].Metadata.Timestamp = timestampPath
		channelRecords[i].Metadata.Snapshot = snapshotPath
		channelRecords[i].Metadata.Targets = topPath
	}
	files["targets/"+targetName] = slices.Clone(req.Artifact)
	index := Index{Schema: 1, Kind: "motchi-qa-release-inventory", Environment: req.Environment, AuthoredAt: now,
		Profile: req.Profiles[0], OSBuild: req.MinOSBuild, ABIMajor: req.RuntimeABI.Major, ABIMinor: req.RuntimeABI.MinMinor,
		Versions: req.Versions,
		Root:     fileRecord("root.json", a.Root), Timestamp: fileRecord(timestampPath, timestampRaw),
		Snapshot: fileRecord(snapshotPath, snapshotRaw), Targets: fileRecord(topPath, topRaw), Channels: channelRecords}
	export := &Export{Index: index, Files: files}
	if err := export.Validate(); err != nil {
		return nil, err
	}
	if err := a.verifyExport(export, client, now); err != nil {
		return nil, err
	}
	return export, nil
}

func (a *Author) assignment(ctx context.Context, req Request, ch ChannelRequest, target policy.TargetIdentity, evidenceDigest string) ([]byte, error) {
	if a.Approver == nil {
		return nil, ErrApproval
	}
	approval, err := a.Approver.Approve(ctx, ApprovalRequest{Channel: ch.Channel, Environment: req.Environment,
		TargetSHA256: target.SHA256, TargetLength: target.Length, EvidenceSHA256: evidenceDigest, Ordinal: ch.PromotionOrdinal})
	if err != nil || !validApproval(ch.Channel, approval) {
		return nil, ErrApproval
	}
	var src struct {
		Source evidenceSource `json:"source"`
	}
	if json.Unmarshal(req.Evidence, &src) != nil {
		return nil, ErrInvalid
	}
	var tag *string
	if strings.TrimSpace(string(src.Source.Tag)) != "null" {
		var parsed evidenceTag
		if json.Unmarshal(src.Source.Tag, &parsed) != nil {
			return nil, ErrInvalid
		}
		tag = &parsed.Name
	}
	record := assignmentRecord{Schema: 1, Kind: "channel-assignment", Environment: string(req.Environment), Channel: string(ch.Channel),
		Target: TargetRecord{Name: target.Name, SHA256: target.SHA256, Length: target.Length}, PromotionOrdinal: ch.PromotionOrdinal,
		SourceCommit: req.SourceCommit, Tag: tag, EvidenceSHA256: evidenceDigest, Approvals: []Approval{approval},
		SignedRole: signedRole{Role: string(ch.Channel), Version: ch.RoleVersion}}
	raw, err := json.Marshal(record)
	if err != nil {
		return nil, ErrInvalid
	}
	return raw, nil
}

func (a *Author) validateTopSigners(root *metadata.RootType) error {
	for _, role := range []string{metadata.TIMESTAMP, metadata.SNAPSHOT, metadata.TARGETS} {
		if err := checkSigners(root, role, a.Keys[role]); err != nil {
			return err
		}
	}
	return nil
}

func (a *Author) validateChannelSigners() error {
	for _, channel := range []string{"stable", "beta", "dev"} {
		threshold := a.Threshold[channel]
		if threshold < 1 || threshold > len(a.Keys[channel]) {
			return ErrSigner
		}
		seen := map[string]bool{}
		for _, signer := range a.Keys[channel] {
			id, _, err := signerKey(signer)
			if err != nil || seen[id] {
				return ErrSigner
			}
			seen[id] = true
		}
	}
	return nil
}

func checkSigners(root *metadata.RootType, role string, signers []signature.Signer) error {
	policyRole := root.Roles[role]
	if policyRole == nil || len(signers) < policyRole.Threshold {
		return ErrSigner
	}
	allowed := map[string]bool{}
	for _, id := range policyRole.KeyIDs {
		allowed[id] = true
	}
	seen := map[string]bool{}
	for _, signer := range signers {
		id, _, err := signerKey(signer)
		if err != nil || !allowed[id] || seen[id] {
			return ErrSigner
		}
		seen[id] = true
	}
	return nil
}

func signRole[M metadata.Roles](doc *metadata.Metadata[M], signers []signature.Signer, threshold int) error {
	if len(signers) < threshold {
		return ErrSigner
	}
	for _, signer := range signers {
		sig, err := doc.Sign(signer)
		if err != nil || !tuf.AdmitsEd25519Signature(sig.Signature) {
			return ErrSigner
		}
	}
	return nil
}

func signerKey(signer signature.Signer) (string, *metadata.Key, error) {
	if signer == nil {
		return "", nil, ErrSigner
	}
	public, err := signer.PublicKey()
	if err != nil {
		return "", nil, err
	}
	ed, ok := public.(ed25519.PublicKey)
	if !ok || !tuf.AdmitsEd25519Key(ed) {
		return "", nil, ErrSigner
	}
	key, err := metadata.KeyFromPublicKey(ed)
	if err != nil || key.Type != metadata.KeyTypeEd25519 || key.Scheme != metadata.KeySchemeEd25519 {
		return "", nil, ErrSigner
	}
	id, err := key.ID()
	return id, key, err
}

func (a *Author) verifyExport(export *Export, root *trustedmetadata.TrustedMetadata, now time.Time) error {
	rootID := policy.MetadataIdentity{Version: root.Root.Signed.Version, SHA256: policy.Digest(a.Root), Length: int64(len(a.Root))}
	for _, row := range export.Index.Channels {
		pkg, err := export.Package(row.Channel)
		if err != nil {
			return err
		}
		host := policy.Host{Environment: export.Index.Environment, Channel: row.Channel, Profile: export.Index.Profile,
			OSBuild: export.Index.OSBuild, ABIMajor: export.Index.ABIMajor, ABIMinor: export.Index.ABIMinor}
		verified, err := tuf.VerifyApplicable(rootID, pkg.Bundle, host, pkg.Name, now)
		if err != nil || verified.Identity.SHA256 != row.Target.SHA256 || verified.Identity.Length != row.Target.Length ||
			verified.Custom.Promotion != row.PromotionOrdinal || verified.Roles.Channel.Version != row.RoleVersion ||
			host.ABIMinor > verified.Custom.RuntimeABI.MaxMinor ||
			verified.VerifyBytes(string(row.Channel)+"/"+pkg.Name, pkg.Target) != nil {
			return ErrRepository
		}
	}
	return nil
}

func (a *Author) validatePrevious(previous *Export, rootVersion int64, now time.Time) error {
	if err := previous.Validate(); err != nil || len(previous.Index.Channels) == 0 {
		return ErrRollback
	}
	previousRoot, err := metadata.Root().FromBytes(previous.Files[previous.Index.Root.Path])
	if err != nil || previous.Index.Root.SHA256 != policy.Digest(a.Root) || previous.Index.Root.Length != int64(len(a.Root)) ||
		previousRoot.Signed.Version != rootVersion || previous.Index.AuthoredAt.After(now) {
		return ErrRollback
	}
	root, err := trustedmetadata.New(a.Root)
	if err != nil {
		return ErrRollback
	}
	if err := a.verifyExport(previous, root, previous.Index.AuthoredAt); err != nil {
		return ErrRollback
	}
	return nil
}

func validateEvidenceSummary(req Request) error {
	if !uniqueJSON(req.Evidence) {
		return ErrInvalid
	}
	decoder := json.NewDecoder(bytes.NewReader(req.Evidence))
	decoder.DisallowUnknownFields()
	var doc completeEvidence
	if decoder.Decode(&doc) != nil || decoder.Decode(new(any)) != io.EOF || doc.Schema != 1 || doc.Kind != "ci-evidence" ||
		doc.Source.Repository != "m4teaaja/Motchi" || doc.Source.Commit != req.SourceCommit || !sourceCommitPattern.MatchString(doc.Source.Commit) ||
		!evidenceRefPattern.MatchString(doc.Source.Ref) || len(doc.Source.Tag) == 0 || len(doc.ChannelAssignment) == 0 ||
		strings.TrimSpace(string(doc.ChannelAssignment)) != "null" || sourceDigestPattern.FindString(doc.Build.ToolchainLockSHA256) == "" || !doc.Build.MatchesLock ||
		len(doc.Build.Invocations) < 1 || len(doc.Build.Invocations) > 16 || doc.CI.Provider != "github-actions" ||
		doc.CI.Workflow != ".github/workflows/ci.yml" || doc.CI.RunID < 1 || doc.CI.RunID > policy.MaxOrdinal ||
		doc.CI.RunAttempt < 1 || doc.CI.RunAttempt > 1000 || (doc.CI.Event != "push" && doc.CI.Event != "workflow_dispatch") ||
		doc.CI.Gate.Name != "ci-gate" || doc.CI.Gate.Conclusion != "success" ||
		len(doc.CI.Checks) < 1 || len(doc.CI.Checks) > 32 || len(doc.Artifacts) < 1 || len(doc.Artifacts) > 64 || len(doc.Tests) < 1 || len(doc.Tests) > 64 {
		return ErrInvalid
	}
	if !validEvidenceTag(doc.Source.Tag, doc.Source.Ref) {
		return ErrInvalid
	}
	for _, invocation := range doc.Build.Invocations {
		if !evidenceText(invocation, 256) {
			return ErrInvalid
		}
	}
	checks := make(map[string]bool, len(doc.CI.Checks))
	for _, check := range doc.CI.Checks {
		if !evidenceCheckPattern.MatchString(check.Name) || check.Conclusion != "success" || checks[check.Name] {
			return ErrInvalid
		}
		checks[check.Name] = true
	}
	for _, name := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		if !checks[name] {
			return ErrInvalid
		}
	}
	logicalName := req.LogicalName
	targetHash := policy.Digest(req.Artifact)
	foundArtifact := false
	artifactDigests := make(map[string]bool, len(doc.Artifacts))
	for _, artifact := range doc.Artifacts {
		validKind := artifact.Kind == "standalone-runtime-exe" || artifact.Kind == "test-report" || artifact.Kind == "toolchain-identity"
		validPlatform := artifact.Platform == "windows-x64" || artifact.Platform == "linux-x64" || artifact.Platform == "any"
		if !evidenceNamePattern.MatchString(artifact.Name) || !validKind || !validPlatform || !sourceDigestPattern.MatchString(artifact.SHA256) ||
			artifact.Length < 0 || artifact.Length > policy.MaxOrdinal {
			return ErrInvalid
		}
		if artifact.Name == logicalName {
			if foundArtifact || artifact.Kind != "standalone-runtime-exe" || artifact.Platform != "windows-x64" ||
				artifact.SHA256 != targetHash || artifact.Length != int64(len(req.Artifact)) {
				return ErrInvalid
			}
			foundArtifact = true
		}
		artifactDigests[artifact.SHA256] = true
	}
	if !foundArtifact {
		return ErrInvalid
	}
	passed := map[string]bool{}
	for _, test := range doc.Tests {
		if !validQualityID(test.ID) || !evidenceText(test.Scope, 200) || !evidenceText(test.Evidence, 200) ||
			(test.Result != "PASS" && test.Result != "FAIL" && test.Result != "BLOCKED" && test.Result != "NOT_RUN") || len(test.ArtifactSHA256) == 0 {
			return ErrInvalid
		}
		if strings.TrimSpace(string(test.ArtifactSHA256)) != "null" {
			var digest string
			if json.Unmarshal(test.ArtifactSHA256, &digest) != nil || !artifactDigests[digest] || digest == targetHash && test.Result != "PASS" {
				return ErrInvalid
			}
			if digest == targetHash && test.Scope == req.Profiles[0] {
				passed[test.ID] = true
			}
		}
	}
	if !passed["Q01"] || !passed["Q12"] {
		return ErrInvalid
	}
	return nil
}

func validEvidenceTag(raw json.RawMessage, ref string) bool {
	if strings.TrimSpace(string(raw)) == "null" {
		return true
	}
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	var tag evidenceTag
	if decoder.Decode(&tag) != nil || decoder.Decode(new(any)) != io.EOF || !evidenceVersionPattern.MatchString(tag.Name) ||
		!sourceCommitPattern.MatchString(tag.Object) || ref != "refs/tags/"+tag.Name {
		return false
	}
	return true
}

func evidenceText(s string, maxRunes int) bool {
	return len(s) > 0 && len([]rune(s)) <= maxRunes && strings.IndexFunc(s, func(r rune) bool { return r < 32 }) < 0
}

func validQualityID(id string) bool {
	if len(id) != 3 || id[:1] != "Q" {
		return false
	}
	n, err := strconv.Atoi(id[1:])
	return err == nil && n >= 1 && n <= 16 && (n < 10 && id[1] == '0' || n >= 10)
}

func uniqueJSON(raw []byte) bool {
	decoder := json.NewDecoder(bytes.NewReader(raw))
	if !scanJSONValue(decoder, 1, 16) {
		return false
	}
	return decoder.Decode(new(any)) == io.EOF
}

func scanJSONValue(decoder *json.Decoder, depth, maxDepth int) bool {
	if depth > maxDepth {
		return false
	}
	token, err := decoder.Token()
	if err != nil {
		return false
	}
	delim, ok := token.(json.Delim)
	if !ok {
		return true
	}
	switch delim {
	case '{':
		seen := make(map[string]bool)
		for decoder.More() {
			keyToken, err := decoder.Token()
			if err != nil {
				return false
			}
			key, ok := keyToken.(string)
			if !ok || seen[key] {
				return false
			}
			seen[key] = true
			if !scanJSONValue(decoder, depth+1, maxDepth) {
				return false
			}
		}
		end, err := decoder.Token()
		return err == nil && end == json.Delim('}')
	case '[':
		for decoder.More() {
			if !scanJSONValue(decoder, depth+1, maxDepth) {
				return false
			}
		}
		end, err := decoder.Token()
		return err == nil && end == json.Delim(']')
	default:
		return false
	}
}

func validRootLayout(root *metadata.RootType) bool {
	if root == nil || !root.ConsistentSnapshot || len(root.Roles) != len(metadata.TOP_LEVEL_ROLE_NAMES) {
		return false
	}
	seen := make(map[string]bool)
	for _, role := range metadata.TOP_LEVEL_ROLE_NAMES {
		entry := root.Roles[role]
		if entry == nil || entry.Threshold < 1 || entry.Threshold > len(entry.KeyIDs) {
			return false
		}
		for _, id := range entry.KeyIDs {
			key := root.Keys[id]
			if key == nil || key.Type != metadata.KeyTypeEd25519 || key.Scheme != metadata.KeySchemeEd25519 || seen[id] {
				return false
			}
			seen[id] = true
		}
	}
	return true
}

func validTargetDescription(req Request) bool {
	if req.DisplayVersion == "" || len(req.DisplayVersion) > 64 || req.RuntimeABI.Major != 1 ||
		req.RuntimeABI.MinMinor < 0 || req.RuntimeABI.MaxMinor < req.RuntimeABI.MinMinor || req.RuntimeABI.MaxMinor > 65535 ||
		req.MinOSBuild < 22000 || req.MinOSBuild > 99999 || len(req.Profiles) != 1 || req.Profiles[0] != "standalone-dev-windows-x64" {
		return false
	}
	c := policy.TargetCustom{Schema: 1, Environment: req.Environment, Product: "motchi", ArtifactKind: "standalone-runtime-exe", DisplayVersion: req.DisplayVersion,
		Platform: "windows-x64", RuntimeABI: req.RuntimeABI, Profiles: slices.Clone(req.Profiles), Compatibility: policy.Compatibility{MinOSBuild: req.MinOSBuild},
		Channel: policy.Dev, Promotion: 1, SourceCommit: req.SourceCommit}
	_, err := policy.ValidateTarget(mustJSON(c), policy.TargetIdentity{Name: strings.Repeat("a", 64) + "." + req.LogicalName, SHA256: strings.Repeat("a", 64), Length: int64(max(1, len(req.Artifact)))},
		policy.Host{Environment: req.Environment, Channel: policy.Dev, Profile: req.Profiles[0], OSBuild: req.MinOSBuild, ABIMajor: 1, ABIMinor: req.RuntimeABI.MinMinor})
	return err == nil
}

func validLogicalName(name string) bool { return name == "motchi-standalone-windows-x64.exe" }

func validChannelRequest(ch ChannelRequest, now time.Time) bool {
	if ch.Channel != policy.Stable && ch.Channel != policy.Beta && ch.Channel != policy.Dev || ch.RoleVersion < 1 ||
		ch.PromotionOrdinal < 1 || ch.PromotionOrdinal > policy.MaxOrdinal || ch.ApplicabilityExpiresAt.Nanosecond() != 0 ||
		!ch.ApplicabilityExpiresAt.After(now) {
		return false
	}
	return true
}

func validApproval(channel policy.Channel, approval Approval) bool {
	if len(approval.Reference) == 0 || len(approval.Reference) > 128 {
		return false
	}
	for _, r := range approval.Reference {
		if !(r >= 'A' && r <= 'Z' || r >= 'a' && r <= 'z' || r >= '0' && r <= '9' || strings.ContainsRune("._:/#-", r)) {
			return false
		}
	}
	if channel == policy.Dev {
		return approval.Role == "automation-dev"
	}
	return approval.Role == "owner"
}

func metaLink(version int64, raw []byte) *metadata.MetaFiles {
	entry, _ := metadata.TargetFile().FromBytes("metadata", raw, "sha256")
	return &metadata.MetaFiles{Version: version, Length: entry.Length, Hashes: entry.Hashes}
}

func fileRecord(path string, raw []byte) FileRecord {
	return FileRecord{Path: path, SHA256: policy.Digest(raw), Length: int64(len(raw))}
}

func maxOrdinal(rows []ChannelRecord) int64 {
	var n int64
	for _, r := range rows {
		if r.PromotionOrdinal > n {
			n = r.PromotionOrdinal
		}
	}
	return n
}
func previousChannelVersion(rows []ChannelRecord, channel policy.Channel) int64 {
	for _, r := range rows {
		if r.Channel == channel {
			return r.RoleVersion
		}
	}
	return 0
}
func mustJSON(v any) []byte { b, _ := json.Marshal(v); return b }
