package tuf_test

import (
	"bytes"
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

var now = time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)

type clock struct{}

func (clock) Now() time.Time { return now }

func host() policy.Host {
	return policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64",
		OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
}

type testKey struct {
	key    *metadata.Key
	id     string
	signer signature.Signer
}

func freshKeys(t *testing.T, n int) []testKey {
	t.Helper()
	keys := make([]testKey, n)
	for i := range keys {
		pub, private, err := ed25519.GenerateKey(rand.Reader)
		must(t, err)
		key, err := metadata.KeyFromPublicKey(pub)
		must(t, err)
		id, err := key.ID()
		must(t, err)
		signer, err := signature.LoadSigner(private, crypto.Hash(0))
		must(t, err)
		keys[i] = testKey{key, id, signer}
	}
	return keys
}

type keyring map[string][]testKey

func fixtureKeys(t *testing.T) keyring {
	return keyring{"root": freshKeys(t, 3), "targets": freshKeys(t, 3),
		"timestamp": freshKeys(t, 1), "snapshot": freshKeys(t, 1), "stable": freshKeys(t, 1),
		"beta": freshKeys(t, 1), "dev": freshKeys(t, 1)}
}

func encode[M metadata.Roles](t *testing.T, doc *metadata.Metadata[M], keys ...testKey) []byte {
	t.Helper()
	for _, key := range keys {
		_, err := doc.Sign(key.signer)
		must(t, err)
	}
	raw, err := doc.ToBytes(false)
	must(t, err)
	return raw
}

func fixtureRoot(t *testing.T, keys keyring, rootKeys []testKey, signers []testKey, version int64) []byte {
	t.Helper()
	root := metadata.Root(now.Add(48 * time.Hour))
	root.Signed.Version = version
	for _, role := range metadata.TOP_LEVEL_ROLE_NAMES {
		roleKeys := keys[role]
		if role == "root" {
			roleKeys = rootKeys
		}
		for _, key := range roleKeys {
			must(t, root.Signed.AddKey(key.key, role))
		}
		if len(roleKeys) == 3 {
			root.Signed.Roles[role].Threshold = 2
		}
	}
	return encode(t, root, signers...)
}

type repository struct {
	bundle     tuf.Bundle
	root       policy.MetadataIdentity
	target     []byte
	name       string
	assignment policy.AssignmentTargetIdentity
}

type repositoryOptions struct {
	version, ordinal        int64
	channelVersion          int64
	timestampSigner         []testKey
	targetsSigner           []testKey
	channelSigner           []testKey
	expires                 time.Time
	environment             policy.Environment
	profile                 string
	includeApplicability    bool
	omitRuntime             bool
	applicabilityExpires    time.Time
	mutateAssignmentCustom  func(*policy.AssignmentTargetCustom)
	targetSHA512            bool
	targetBadSHA512         bool
	targetUnsupportedHash   string
	metadataSHA512          bool
	metadataBadSHA512       bool
	metadataUnsupportedHash string
}

func makeRepository(t *testing.T, keys keyring, opts repositoryOptions) repository {
	t.Helper()
	expires := opts.expires
	if expires.IsZero() {
		expires = now.Add(time.Hour)
	}
	if opts.environment == "" {
		opts.environment = policy.Test
	}
	if opts.profile == "" {
		opts.profile = host().Profile
	}
	if opts.channelVersion == 0 {
		opts.channelVersion = opts.version
	}
	payload := []byte("synthetic standalone payload for release verification")
	name := policy.Digest(payload) + ".motchi-standalone-windows-x64.exe"
	entry, err := metadata.TargetFile().FromBytes("dev/"+name, payload, "sha256")
	must(t, err)
	if opts.targetSHA512 || opts.targetBadSHA512 {
		sum := sha512.Sum512(payload)
		if opts.targetBadSHA512 {
			sum[0] ^= 1
		}
		entry.Hashes["sha512"] = sum[:]
	}
	if opts.targetUnsupportedHash != "" {
		entry.Hashes[opts.targetUnsupportedHash] = bytes.Repeat([]byte{0x5a}, 32)
	}
	targetCustom := policy.TargetCustom{
		Schema: 1, Environment: opts.environment, Product: "motchi", ArtifactKind: "standalone-runtime-exe",
		DisplayVersion: "1.0.0", Platform: "windows-x64", RuntimeABI: policy.RuntimeABI{Major: 1},
		Profiles: []string{opts.profile}, Compatibility: policy.Compatibility{MinOSBuild: 22000},
		Channel: policy.Dev, Promotion: opts.ordinal, SourceCommit: strings.Repeat("a", 40),
	}
	custom, err := json.Marshal(map[string]policy.TargetCustom{"motchi": targetCustom})
	must(t, err)
	customRaw := json.RawMessage(custom)
	entry.Custom = &customRaw
	bundle := tuf.Bundle{Root: fixtureRoot(t, keys, keys["root"], keys["root"][:2], 1)}
	top := metadata.Targets(now.Add(time.Hour))
	top.Signed.Version = opts.version
	top.Signed.Delegations = &metadata.Delegations{Keys: map[string]*metadata.Key{}}
	snapshot := metadata.Snapshot(now.Add(time.Hour))
	snapshot.Signed.Version = opts.version
	var rAssignment policy.AssignmentTargetIdentity
	for _, role := range []string{"stable", "beta", "dev"} {
		key := keys[role][0]
		top.Signed.Delegations.Keys[key.id] = key.key
		top.Signed.Delegations.Roles = append(top.Signed.Delegations.Roles, metadata.DelegatedRole{
			Name: role, KeyIDs: []string{key.id}, Threshold: 1, Terminating: true, Paths: []string{role + "/*"},
		})
		channel := metadata.Targets(now.Add(time.Hour))
		channel.Signed.Version = opts.channelVersion
		signers := keys[role]
		if role == "dev" {
			if !opts.omitRuntime {
				channel.Signed.Targets["dev/"+name] = entry
			}
			if opts.includeApplicability {
				assignmentBody := []byte("disposable signed assignment fixture")
				assignmentPath := "dev/" + name + ".assignment.json"
				assignmentEntry, err := metadata.TargetFile().FromBytes(assignmentPath, assignmentBody, "sha256")
				must(t, err)
				assignment := policy.AssignmentTargetIdentity{Name: assignmentPath,
					SHA256: policy.Digest(assignmentBody), Length: int64(len(assignmentBody))}
				appExpires := opts.applicabilityExpires
				if appExpires.IsZero() {
					appExpires = now.Add(30 * time.Minute)
				}
				descriptor := policy.AssignmentTargetCustom{Schema: 1, Kind: "channel-assignment-descriptor",
					Environment: opts.environment, Channel: policy.Dev, AssignmentTarget: assignment,
					Target:           policy.TargetIdentity{Name: name, SHA256: policy.Digest(payload), Length: int64(len(payload))},
					PromotionOrdinal: opts.ordinal, SourceCommit: targetCustom.SourceCommit,
					EvidenceSHA256:         policy.Digest([]byte("disposable evidence fixture")),
					SignedRole:             policy.SignedRole{Role: policy.Dev, Version: opts.channelVersion},
					ApplicabilityExpiresAt: appExpires.UTC().Format("2006-01-02T15:04:05Z")}
				if opts.mutateAssignmentCustom != nil {
					opts.mutateAssignmentCustom(&descriptor)
				}
				assignmentCustom, err := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": descriptor})
				must(t, err)
				customRaw := json.RawMessage(assignmentCustom)
				assignmentEntry.Custom = &customRaw
				channel.Signed.Targets[assignmentPath] = assignmentEntry
				rAssignment = assignment
			}
			if opts.channelSigner != nil {
				signers = opts.channelSigner
			}
		}
		raw := encode(t, channel, signers...)
		if role == "dev" {
			bundle.Channel = raw
		}
		roleVersion := opts.version
		if role == "dev" {
			roleVersion = opts.channelVersion
		}
		snapshot.Signed.Meta[role+".json"] = link(roleVersion, raw)
	}
	if opts.targetsSigner == nil {
		opts.targetsSigner = keys["targets"][:2]
	}
	bundle.Targets = encode(t, top, opts.targetsSigner...)
	snapshot.Signed.Meta["targets.json"] = link(opts.version, bundle.Targets)
	bundle.Snapshot = encode(t, snapshot, keys["snapshot"]...)
	timestamp := metadata.Timestamp(expires)
	timestamp.Signed.Version = opts.version
	timestamp.Signed.Meta["snapshot.json"] = link(opts.version, bundle.Snapshot)
	if opts.metadataSHA512 || opts.metadataBadSHA512 {
		sum := sha512.Sum512(bundle.Snapshot)
		if opts.metadataBadSHA512 {
			sum[0] ^= 1
		}
		timestamp.Signed.Meta["snapshot.json"].Hashes["sha512"] = sum[:]
	}
	if opts.metadataUnsupportedHash != "" {
		timestamp.Signed.Meta["snapshot.json"].Hashes[opts.metadataUnsupportedHash] = bytes.Repeat([]byte{0x5a}, 32)
	}
	if opts.timestampSigner == nil {
		opts.timestampSigner = keys["timestamp"]
	}
	bundle.Timestamp = encode(t, timestamp, opts.timestampSigner...)
	return repository{bundle: bundle, root: rootIdentity(1, bundle.Root), target: payload, name: name,
		assignment: rAssignment}
}

func rootIdentity(version int64, raw []byte) policy.MetadataIdentity {
	return policy.MetadataIdentity{Version: version, Length: int64(len(raw)), SHA256: policy.Digest(raw)}
}

func link(version int64, raw []byte) *metadata.MetaFiles {
	sum := sha256.Sum256(raw)
	return &metadata.MetaFiles{Version: version, Length: int64(len(raw)), Hashes: metadata.Hashes{"sha256": sum[:]}}
}

func must(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

type launchDouble struct {
	store          policy.Store
	launches       int
	targetRequests int
}

func newPipeline(t *testing.T, root policy.MetadataIdentity) *launchDouble {
	t.Helper()
	s := policy.Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: clock{},
		ClockPolicy: policy.ClockPolicy{Earliest: now.Add(-time.Hour), Latest: now.Add(48 * time.Hour), MaxRegression: 5 * time.Minute},
		Timeout:     20 * time.Second}
	must(t, s.Enroll(context.Background(), policy.Test, root))
	return &launchDouble{store: s}
}

func (p *launchDouble) try(r repository, requested, observed string, payload []byte) error {
	ctx := context.Background()
	st, err := p.store.Snapshot(ctx)
	if err != nil {
		return err
	}
	effective, err := p.store.ClockPolicy.Check(p.store.Clock.Now(), st.LastTrustedNano)
	if err != nil {
		return err
	}
	verified, err := tuf.Verify(st.Root, r.bundle, host(), requested, effective)
	if err != nil {
		return err
	}
	if err := verified.VerifyBytes(observed, payload); err != nil {
		return err
	}
	if err := p.store.Accept(ctx, policy.Test, verified.Roles, verified.Identity, verified.Custom, verified.Expires); err != nil {
		return err
	}
	p.launches++
	return nil
}

func (p *launchDouble) tryRepository(r repository) error {
	return p.try(r, r.name, "dev/"+r.name, r.target)
}

func (p *launchDouble) tryApplicable(r repository) error {
	ctx := context.Background()
	st, err := p.store.Snapshot(ctx)
	if err != nil {
		return err
	}
	effective, err := p.store.ClockPolicy.Check(p.store.Clock.Now(), st.LastTrustedNano)
	if err != nil {
		return err
	}
	verified, err := tuf.VerifyApplicable(st.Root, r.bundle, host(), r.name, effective)
	if err != nil {
		return err
	}
	if err := p.store.CheckApplicable(ctx, policy.Test, verified.Roles, verified.Identity,
		verified.Custom, verified.Applicability, verified.Expires); err != nil {
		return err
	}
	p.targetRequests++ // The target route is reachable only after metadata preflight.
	if err := verified.VerifyBytes("dev/"+r.name, r.target); err != nil {
		return err
	}
	if err := p.store.AcceptApplicable(ctx, policy.Test, verified.Roles, verified.Identity,
		verified.Custom, verified.Applicability, verified.Expires); err != nil {
		return err
	}
	p.launches++
	return nil
}

func expectReject(t *testing.T, p *launchDouble, phase string, want error, attempt func() error) {
	t.Helper()
	before, err := os.ReadFile(p.store.Path)
	must(t, err)
	p.launches = 0
	err = attempt()
	if p.launches != 0 || !errors.Is(err, want) || (phase != "" && !strings.HasPrefix(err.Error(), "TUF "+phase+":")) {
		t.Fatalf("phase %q, want %v and 0 launches, got %v and %d launches", phase, want, err, p.launches)
	}
	after, err := os.ReadFile(p.store.Path)
	must(t, err)
	if !bytes.Equal(before, after) {
		t.Fatal("rejected candidate changed state")
	}
}

func TestSignedRepositoryVerification(t *testing.T) {
	keys := fixtureKeys(t)
	base := makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1})
	p := newPipeline(t, base.root)
	must(t, p.tryRepository(base))
	if p.launches != 1 {
		t.Fatalf("verified candidate reached %d launch checks", p.launches)
	}
	t.Logf("disposable fixture SHA-256 root=%s timestamp=%s snapshot=%s targets=%s channel=%s payload=%s",
		base.root.SHA256, policy.Digest(base.bundle.Timestamp), policy.Digest(base.bundle.Snapshot),
		policy.Digest(base.bundle.Targets), policy.Digest(base.bundle.Channel), policy.Digest(base.target))

	for _, tc := range []struct {
		name, phase string
		want        error
		mutate      func(*repository, *string, *string, *[]byte)
	}{
		{"wrong key signature", "timestamp", tuf.ErrSignature, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle.Timestamp = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, timestampSigner: freshKeys(t, 1)}).bundle.Timestamp
		}},
		{"wrong role signature", "channel", tuf.ErrSignature, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, channelSigner: keys["beta"]}).bundle
		}},
		{"threshold shortfall", "targets", tuf.ErrSignature, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, targetsSigner: keys["targets"][:1]}).bundle
		}},
		{"wrong trust root", "root", tuf.ErrBinding, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle.Root = fixtureRoot(t, fixtureKeys(t), keys["root"], keys["root"][:2], 1)
		}},
		{"malformed metadata", "timestamp", tuf.ErrMetadata, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle.Timestamp = []byte(`{"signed":`)
		}},
		{"duplicate metadata member", "timestamp", tuf.ErrMetadata, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle.Timestamp = append([]byte(`{"signatures":[],`), r.bundle.Timestamp[1:]...)
		}},
		{"mixed metadata", "snapshot", tuf.ErrBinding, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle.Snapshot = makeRepository(t, keys, repositoryOptions{version: 2, ordinal: 2}).bundle.Snapshot
		}},
		{"expired metadata", "timestamp", policy.ErrExpired, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, expires: now.Add(-time.Second)}).bundle
		}},
		{"expiry equality", "chain", policy.ErrExpired, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, expires: now}).bundle
		}},
		{"wrong environment", "custom", policy.ErrInvalid, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, environment: policy.Staging}).bundle
		}},
		{"unknown profile", "custom", policy.ErrInvalid, func(r *repository, _, _ *string, _ *[]byte) {
			r.bundle = makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1, profile: "unknown"}).bundle
		}},
		{"exact byte corruption", "", tuf.ErrTarget, func(_ *repository, _, _ *string, payload *[]byte) {
			(*payload)[len(*payload)-1] ^= 1
		}},
		{"target truncation", "", tuf.ErrTarget, func(_ *repository, _, _ *string, payload *[]byte) {
			*payload = (*payload)[:len(*payload)-1]
		}},
		{"target request path mutation", "target", tuf.ErrTarget, func(_ *repository, requested, _ *string, _ *[]byte) {
			*requested = "dev/../" + *requested
		}},
		{"observed path mutation", "", tuf.ErrTarget, func(_ *repository, _, observed *string, _ *[]byte) {
			*observed = strings.Replace(*observed, "dev/", "beta/", 1)
		}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := base
			p := newPipeline(t, base.root)
			requested, observed, payload := r.name, "dev/"+r.name, bytes.Clone(r.target)
			tc.mutate(&r, &requested, &observed, &payload)
			expectReject(t, p, tc.phase, tc.want, func() error { return p.try(r, requested, observed, payload) })
		})
	}
}

func TestSignedReplayRollbackAndForwardRenewal(t *testing.T) {
	keys := fixtureKeys(t)
	previous := makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1})
	current := makeRepository(t, keys, repositoryOptions{version: 2, ordinal: 2})
	p := newPipeline(t, current.root)
	must(t, p.tryRepository(current))
	for _, tc := range []struct {
		name string
		r    repository
	}{
		{"replayed graph", previous},
		{"lower ordinal at newer versions", makeRepository(t, keys, repositoryOptions{version: 3, ordinal: 1})},
		{"equal role version changed envelope", makeRepository(t, keys, repositoryOptions{version: 2, ordinal: 2, expires: now.Add(2 * time.Hour)})},
	} {
		t.Run(tc.name, func(t *testing.T) {
			expectReject(t, p, "", policy.ErrRollback, func() error { return p.tryRepository(tc.r) })
		})
	}
	renewal := makeRepository(t, keys, repositoryOptions{version: 3, ordinal: 2})
	must(t, p.tryRepository(renewal))
	if p.launches != 1 {
		t.Fatalf("fresh exact-artifact renewal reached %d launch checks", p.launches)
	}
}

func TestSignedAuthenticatedRootRotation(t *testing.T) {
	keys := fixtureKeys(t)
	r := makeRepository(t, keys, repositoryOptions{version: 1, ordinal: 1})
	p := newPipeline(t, r.root)
	replacement := freshKeys(t, 3)
	foreign := fixtureRoot(t, keys, replacement, replacement[:2], 2)
	expectReject(t, p, "rotation", tuf.ErrSignature, func() error {
		_, err := tuf.VerifyRotation(r.root, r.bundle.Root, foreign)
		return err
	})
	signers := append(append([]testKey{}, keys["root"][:2]...), replacement[:2]...)
	short := fixtureRoot(t, keys, replacement, signers[:3], 2)
	expectReject(t, p, "rotation", tuf.ErrSignature, func() error {
		_, err := tuf.VerifyRotation(r.root, r.bundle.Root, short)
		return err
	})
	rotation := fixtureRoot(t, keys, replacement, signers, 2)
	id, err := tuf.VerifyRotation(r.root, r.bundle.Root, rotation)
	must(t, err)
	if id != rootIdentity(2, rotation) {
		t.Fatal("rotated root identity did not bind exact verified bytes")
	}
	must(t, p.store.RotateRoot(context.Background(), policy.Test, r.root, id))
	expectReject(t, p, "root", tuf.ErrBinding, func() error { return p.tryRepository(r) })
	r.bundle.Root = rotation
	must(t, p.tryRepository(r))
	if p.launches != 1 {
		t.Fatalf("valid rotation reached %d launch checks", p.launches)
	}
	t.Logf("disposable rotated root SHA-256 %s", id.SHA256)
}
