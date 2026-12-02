// Package tuf verifies a bounded standalone release graph with go-tuf's
// trustedmetadata client. The caller supplies independently enrolled root
// bytes, authorized transport responses and the effective trusted time.
package tuf

import (
	"bytes"
	"crypto/ed25519"
	"encoding/hex"
	"encoding/json"
	jsontext "encoding/json/jsontext"
	jsonv2 "encoding/json/v2"
	"errors"
	"fmt"
	"io"
	"strings"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/theupdateframework/go-tuf/v2/metadata"
	"github.com/theupdateframework/go-tuf/v2/metadata/trustedmetadata"
)

var (
	ErrMetadata  = errors.New("invalid TUF metadata")
	ErrSignature = errors.New("TUF signature threshold unmet")
	ErrBinding   = errors.New("TUF metadata binding mismatch")
	ErrTarget    = errors.New("TUF target identity mismatch")
)

type Bundle struct {
	Root, Timestamp, Snapshot, Targets, Channel []byte
}

type VerifiedTarget struct {
	Identity      policy.TargetIdentity
	Custom        policy.TargetCustom
	Applicability policy.Applicability
	Roles         policy.RoleFloors
	Expires       time.Time
	repoPath      string
	file          *metadata.TargetFiles
}

// VerifyBytes checks the selected path and exact immutable payload. The caller
// owns these bytes and must bind them to the final staging and launch handle.
func (v VerifiedTarget) VerifyBytes(repoPath string, payload []byte) error {
	if v.file == nil || repoPath != v.repoPath || int64(len(payload)) != v.file.Length ||
		v.file.VerifyLengthHashes(payload) != nil {
		return ErrTarget
	}
	return nil
}

// VerifyRotation validates one consecutive rotation through both thresholds.
// Persist the returned identity and retain the exact new root bytes together.
func VerifyRotation(enrolled policy.MetadataIdentity, root, next []byte) (policy.MetadataIdentity, error) {
	client, err := openRoot(enrolled, root)
	if err != nil {
		return policy.MetadataIdentity{}, err
	}
	if !validDocument(next, policy.MaxRootBytes) {
		return policy.MetadataIdentity{}, stage("rotation", ErrMetadata)
	}
	previous := client.Root
	rotated, err := client.UpdateRoot(next)
	if err != nil {
		return policy.MetadataIdentity{}, stage("rotation", classify(err))
	}
	result := identity(rotated.Signed.Version, next)
	if !result.Valid(policy.MaxRootBytes) || !validRootLayout(&rotated.Signed) {
		return policy.MetadataIdentity{}, stage("rotation", ErrMetadata)
	}
	if err := requireStrictRootSignatures(previous, metadata.ROOT, rotated); err != nil {
		return policy.MetadataIdentity{}, stage("rotation", classify(err))
	}
	if err := requireStrictRootSignatures(rotated, metadata.ROOT, rotated); err != nil {
		return policy.MetadataIdentity{}, stage("rotation", classify(err))
	}
	return result, nil
}

func Verify(enrolled policy.MetadataIdentity, bundle Bundle, host policy.Host, name string, now time.Time) (VerifiedTarget, error) {
	return verify(enrolled, bundle, host, name, now, false)
}

// VerifyApplicable authenticates the assignment companion's signed
// applicability descriptor before the caller requests runtime target bytes.
// Verify remains the frozen V1 path and does not infer applicability from TUF
// role expiry.
func VerifyApplicable(enrolled policy.MetadataIdentity, bundle Bundle, host policy.Host,
	name string, now time.Time) (VerifiedTarget, error) {
	return verify(enrolled, bundle, host, name, now, true)
}

func verify(enrolled policy.MetadataIdentity, bundle Bundle, host policy.Host, name string,
	now time.Time, requireApplicability bool) (VerifiedTarget, error) {
	client, err := openRoot(enrolled, bundle.Root)
	if err != nil {
		return VerifiedTarget{}, err
	}
	client.RefTime = now.UTC()
	if err := policy.CheckExpiry(now, client.Root.Signed.Expires); err != nil {
		return VerifiedTarget{}, stage("root", err)
	}

	if !validDocument(bundle.Timestamp, policy.MaxTimestampBytes) {
		return VerifiedTarget{}, stage("timestamp", ErrMetadata)
	}
	timestamp, err := client.UpdateTimestamp(bundle.Timestamp)
	if err != nil {
		return VerifiedTarget{}, stage("timestamp", classify(err))
	}
	if err := requireStrictRootSignatures(client.Root, metadata.TIMESTAMP, timestamp); err != nil {
		return VerifiedTarget{}, stage("timestamp", classify(err))
	}
	if !bound(timestamp.Signed.Meta["snapshot.json"]) {
		return VerifiedTarget{}, stage("snapshot", ErrBinding)
	}

	if !validDocument(bundle.Snapshot, policy.MaxSnapshotBytes) {
		return VerifiedTarget{}, stage("snapshot", ErrMetadata)
	}
	snapshot, err := client.UpdateSnapshot(bundle.Snapshot, false)
	if err != nil {
		return VerifiedTarget{}, stage("snapshot", classify(err))
	}
	if err := requireStrictRootSignatures(client.Root, metadata.SNAPSHOT, snapshot); err != nil {
		return VerifiedTarget{}, stage("snapshot", classify(err))
	}
	if !bound(snapshot.Signed.Meta["targets.json"]) {
		return VerifiedTarget{}, stage("targets", ErrBinding)
	}

	if !validDocument(bundle.Targets, policy.MaxTargetsBytes) {
		return VerifiedTarget{}, stage("targets", ErrMetadata)
	}
	targets, err := client.UpdateTargets(bundle.Targets)
	if err != nil {
		return VerifiedTarget{}, stage("targets", classify(err))
	}
	if err := requireStrictRootSignatures(client.Root, metadata.TARGETS, targets); err != nil {
		return VerifiedTarget{}, stage("targets", classify(err))
	}
	channel := string(host.Channel)
	if !validChannelLayout(&client.Root.Signed, targets.Signed.Delegations) {
		return VerifiedTarget{}, stage("channel", ErrMetadata)
	}
	if channel != "stable" && channel != "beta" && channel != "dev" {
		return VerifiedTarget{}, stage("channel", policy.ErrInvalid)
	}
	if !bound(snapshot.Signed.Meta[channel+".json"]) {
		return VerifiedTarget{}, stage("channel", ErrBinding)
	}

	if !validDocument(bundle.Channel, policy.MaxTargetsBytes) {
		return VerifiedTarget{}, stage("channel", ErrMetadata)
	}
	delegated, err := client.UpdateDelegatedTargets(bundle.Channel, channel, metadata.TARGETS)
	if err != nil {
		return VerifiedTarget{}, stage("channel", classify(err))
	}
	if err := requireStrictChannelSignatures(targets, channel, delegated); err != nil {
		return VerifiedTarget{}, stage("channel", classify(err))
	}
	expires := earliest(timestamp.Signed.Expires, snapshot.Signed.Expires, targets.Signed.Expires,
		delegated.Signed.Expires, client.Root.Signed.Expires)
	if err := policy.CheckExpiry(now, expires); err != nil {
		return VerifiedTarget{}, stage("chain", err)
	}
	if delegated.Signed.Delegations != nil || strings.ContainsAny(name, `/\`) {
		return VerifiedTarget{}, stage("target", ErrTarget)
	}
	repoPath := channel + "/" + name
	entry := delegated.Signed.Targets[repoPath]
	if entry == nil || len(entry.Hashes["sha256"]) != 32 || entry.Custom == nil {
		return VerifiedTarget{}, stage("target", ErrTarget)
	}
	target := policy.TargetIdentity{Name: name, SHA256: hex.EncodeToString(entry.Hashes["sha256"]), Length: entry.Length}
	var custom map[string]json.RawMessage
	if len(*entry.Custom) > policy.MaxTargetCustomBytes+64 || jsonv2.Unmarshal(*entry.Custom, &custom) != nil || len(custom) != 1 {
		return VerifiedTarget{}, stage("custom", policy.ErrInvalid)
	}
	fields, err := policy.ValidateTarget(custom["motchi"], target, host)
	if err != nil {
		return VerifiedTarget{}, stage("custom", err)
	}
	floors := policy.RoleFloors{Root: enrolled,
		Timestamp: identity(timestamp.Signed.Version, bundle.Timestamp),
		Snapshot:  identity(snapshot.Signed.Version, bundle.Snapshot),
		Targets:   identity(targets.Signed.Version, bundle.Targets),
		Channel:   identity(delegated.Signed.Version, bundle.Channel)}
	if !floors.Valid() {
		return VerifiedTarget{}, stage("chain", ErrMetadata)
	}
	var applicability policy.Applicability
	if requireApplicability {
		if err := validateAssignmentPairs(delegated.Signed.Targets, channel); err != nil {
			return VerifiedTarget{}, stage("assignment", err)
		}
		assignmentPath := repoPath + ".assignment.json"
		assignmentEntry := delegated.Signed.Targets[assignmentPath]
		if assignmentEntry == nil || assignmentEntry.Custom == nil || assignmentEntry.Length < 1 ||
			assignmentEntry.Length > policy.MaxAssignmentBytes || len(assignmentEntry.Hashes["sha256"]) != 32 {
			return VerifiedTarget{}, stage("assignment", policy.ErrInvalid)
		}
		assignment := policy.AssignmentTargetIdentity{Name: assignmentPath,
			SHA256: hex.EncodeToString(assignmentEntry.Hashes["sha256"]), Length: assignmentEntry.Length}
		app, err := policy.ValidateAssignmentCustom(*assignmentEntry.Custom, assignment, target, fields, floors.Channel, host)
		if err != nil {
			return VerifiedTarget{}, stage("assignment-custom", err)
		}
		if err = policy.CheckExpiry(now, app.Expires); err != nil {
			return VerifiedTarget{}, stage("applicability", err)
		}
		applicability = app
		expires = earliest(expires, app.Expires)
	}
	return VerifiedTarget{Identity: target, Custom: fields, Applicability: applicability, Expires: expires,
		Roles: floors, repoPath: repoPath, file: entry}, nil
}

func validateAssignmentPairs(entries map[string]*metadata.TargetFiles, channel string) error {
	prefix := channel + "/"
	for path, entry := range entries {
		name, ok := strings.CutPrefix(path, prefix)
		if !ok || strings.ContainsAny(name, `/\\`) || entry == nil {
			return policy.ErrInvalid
		}
		base, companion := strings.CutSuffix(name, ".assignment.json")
		if !companion {
			continue
		}
		runtime := entries[prefix+base]
		if runtime == nil || !bound(&metadata.MetaFiles{Length: runtime.Length, Hashes: runtime.Hashes}) ||
			!strings.HasPrefix(base, hex.EncodeToString(runtime.Hashes["sha256"])+".") {
			return policy.ErrInvalid
		}
	}
	return nil
}

func openRoot(enrolled policy.MetadataIdentity, raw []byte) (*trustedmetadata.TrustedMetadata, error) {
	if !enrolled.Valid(policy.MaxRootBytes) || !validDocument(raw, policy.MaxRootBytes) ||
		enrolled != identity(enrolled.Version, raw) {
		return nil, stage("root", ErrBinding)
	}
	client, err := trustedmetadata.New(raw)
	if err != nil {
		return nil, stage("root", classify(err))
	}
	if client.Root.Signed.Version != enrolled.Version || !validRootLayout(&client.Root.Signed) {
		return nil, stage("root", ErrMetadata)
	}
	if err := requireStrictRootSignatures(client.Root, metadata.ROOT, client.Root); err != nil {
		return nil, stage("root", classify(err))
	}
	return client, nil
}

func validDocument(raw []byte, maxBytes int) bool {
	if len(raw) == 0 || len(raw) > maxBytes {
		return false
	}
	d := jsontext.NewDecoder(bytes.NewReader(raw))
	if d.PeekKind() != '{' || !scanJSONValue(d, 1, 24) {
		return false
	}
	_, err := d.ReadToken()
	return err == io.EOF
}

func scanJSONValue(d *jsontext.Decoder, depth, maxDepth int) bool {
	if depth > maxDepth {
		return false
	}
	token, err := d.ReadToken()
	if err != nil {
		return false
	}
	switch token.Kind() {
	case '{':
		seen := make(map[string]struct{})
		for d.PeekKind() == '"' {
			key, err := d.ReadToken()
			if err != nil {
				return false
			}
			if _, duplicate := seen[key.String()]; duplicate {
				return false
			}
			seen[key.String()] = struct{}{}
			if !scanJSONValue(d, depth+1, maxDepth) {
				return false
			}
		}
		close, err := d.ReadToken()
		return err == nil && close.Kind() == '}'
	case '[':
		for d.PeekKind() != ']' {
			if !scanJSONValue(d, depth+1, maxDepth) {
				return false
			}
		}
		close, err := d.ReadToken()
		return err == nil && close.Kind() == ']'
	default:
		return true
	}
}

func bound(meta *metadata.MetaFiles) bool {
	return meta != nil && meta.Length > 0 && len(meta.Hashes["sha256"]) == 32
}

func identity(version int64, data []byte) policy.MetadataIdentity {
	return policy.MetadataIdentity{Version: version, SHA256: policy.Digest(data), Length: int64(len(data))}
}

func validRootLayout(root *metadata.RootType) bool {
	if !root.ConsistentSnapshot || len(root.Roles) != len(metadata.TOP_LEVEL_ROLE_NAMES) {
		return false
	}
	used := map[string]bool{}
	for _, name := range metadata.TOP_LEVEL_ROLE_NAMES {
		role := root.Roles[name]
		if role == nil || !validKeys(root.Keys, role.KeyIDs, role.Threshold, used) {
			return false
		}
	}
	return true
}

func validChannelLayout(root *metadata.RootType, d *metadata.Delegations) bool {
	if d == nil || d.SuccinctRoles != nil || len(d.Roles) != 3 {
		return false
	}
	keys := map[string]bool{}
	for _, role := range root.Roles {
		for _, id := range role.KeyIDs {
			keys[strings.ToLower(root.Keys[id].Value.PublicKey)] = true
		}
	}
	names := map[string]bool{"stable": true, "beta": true, "dev": true}
	for _, role := range d.Roles {
		if !names[role.Name] || !role.Terminating || len(role.PathHashPrefixes) != 0 ||
			len(role.Paths) != 1 || role.Paths[0] != role.Name+"/*" ||
			!validKeys(d.Keys, role.KeyIDs, role.Threshold, keys) {
			return false
		}
		delete(names, role.Name)
	}
	return true
}

func validKeys(keys map[string]*metadata.Key, ids []string, threshold int, used map[string]bool) bool {
	if threshold < 1 || threshold > len(ids) {
		return false
	}
	for _, id := range ids {
		key := keys[id]
		if key == nil || key.Type != metadata.KeyTypeEd25519 || key.Scheme != metadata.KeySchemeEd25519 {
			return false
		}
		derivedID, err := key.ID()
		if err != nil || derivedID != id {
			return false
		}
		publicKey, err := key.ToPublicKey()
		ed, ok := publicKey.(ed25519.PublicKey)
		if err != nil || !ok || !AdmitsEd25519Key(ed) || used[hex.EncodeToString(ed)] {
			return false
		}
		used[hex.EncodeToString(ed)] = true
	}
	return true
}

func earliest(first time.Time, rest ...time.Time) time.Time {
	for _, t := range rest {
		if t.Before(first) {
			first = t
		}
	}
	return first
}

func stage(phase string, reason error) error { return fmt.Errorf("TUF %s: %w", phase, reason) }

func classify(err error) error {
	switch {
	case errors.Is(err, &metadata.ErrUnsignedMetadata{}):
		return ErrSignature
	case errors.Is(err, &metadata.ErrExpiredMetadata{}):
		return policy.ErrExpired
	case errors.Is(err, &metadata.ErrLengthOrHashMismatch{}):
		return ErrBinding
	case errors.Is(err, &metadata.ErrBadVersionNumber{}), errors.Is(err, &metadata.ErrEqualVersionNumber{}):
		return policy.ErrRollback
	default:
		return ErrMetadata
	}
}
