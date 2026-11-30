package provisioner_test

import (
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"io"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

type signingFixture struct {
	key    *metadata.Key
	signer signature.Signer
}

type fixtureClock struct{ value time.Time }

func (c fixtureClock) Now() time.Time { return c.value }

type releaseFixture struct {
	root    []byte
	signers map[string]signingFixture
}

func newReleaseFixture(t *testing.T, seed byte) releaseFixture {
	t.Helper()
	signers := make(map[string]signingFixture)
	r := metadata.Root(fixtureNow.Add(2 * time.Hour))
	for i, role := range []string{"root", "timestamp", "snapshot", "targets", "stable", "beta", "dev"} {
		// Deterministic disposable signing keys, created solely inside this test binary.
		b := sha256.Sum256([]byte{seed, byte(i)})
		private := ed25519.NewKeyFromSeed(b[:])
		key, err := metadata.KeyFromPublicKey(private.Public())
		must(t, err)
		signer, err := signature.LoadSigner(private, crypto.Hash(0))
		must(t, err)
		signers[role] = signingFixture{key, signer}
		if i < 4 {
			must(t, r.Signed.AddKey(key, role))
		}
	}
	return releaseFixture{seal(t, r, signers["root"]), signers}
}
func seal[T metadata.Roles](t *testing.T, d *metadata.Metadata[T], k signingFixture) []byte {
	t.Helper()
	_, err := d.Sign(k.signer)
	must(t, err)
	raw, err := d.ToBytes(false)
	must(t, err)
	return raw
}
func signedLink(raw []byte, version int64) *metadata.MetaFiles {
	hash := sha256.Sum256(raw)
	return &metadata.MetaFiles{Version: version, Length: int64(len(raw)), Hashes: metadata.Hashes{"sha256": hash[:]}}
}
func (f releaseFixture) bundle(t *testing.T, version, ordinal int64, expiration time.Time) provisioner.MetadataBundle {
	t.Helper()
	stable := metadata.Targets(fixtureNow.Add(time.Hour))
	stable.Signed.Version = version
	entry, err := metadata.TargetFile().FromBytes("stable/"+target, payload, "sha256")
	must(t, err)
	custom, err := json.Marshal(map[string]policy.TargetCustom{"motchi": {
		Schema: 1, Environment: policy.Test, Product: "motchi", ArtifactKind: "standalone-runtime-exe",
		DisplayVersion: "1.0.0", Platform: "windows-x64", RuntimeABI: policy.RuntimeABI{Major: 1},
		Profiles: []string{fixtureHost.Profile}, Compatibility: policy.Compatibility{MinOSBuild: 22000},
		Channel: policy.Stable, Promotion: ordinal, SourceCommit: strings.Repeat("f", 40),
	}})
	must(t, err)
	rawCustom := json.RawMessage(custom)
	entry.Custom = &rawCustom
	stable.Signed.Targets["stable/"+target] = entry
	channel := seal(t, stable, f.signers["stable"])

	top := metadata.Targets(fixtureNow.Add(time.Hour))
	top.Signed.Version = version
	top.Signed.Delegations = &metadata.Delegations{Keys: map[string]*metadata.Key{}}
	for _, name := range []string{"stable", "beta", "dev"} {
		key := f.signers[name].key
		id, err := key.ID()
		must(t, err)
		top.Signed.Delegations.Keys[id] = key
		top.Signed.Delegations.Roles = append(top.Signed.Delegations.Roles, metadata.DelegatedRole{
			Name: name, KeyIDs: []string{id}, Threshold: 1, Terminating: true, Paths: []string{name + "/*"},
		})
	}
	targets := seal(t, top, f.signers["targets"])
	snap := metadata.Snapshot(fixtureNow.Add(time.Hour))
	snap.Signed.Version = version
	snap.Signed.Meta["targets.json"] = signedLink(targets, version)
	snap.Signed.Meta["stable.json"] = signedLink(channel, version)
	snapshot := seal(t, snap, f.signers["snapshot"])
	ts := metadata.Timestamp(expiration)
	ts.Signed.Version = version
	ts.Signed.Meta["snapshot.json"] = signedLink(snapshot, version)
	return provisioner.MetadataBundle{Root: f.root, Timestamp: seal(t, ts, f.signers["timestamp"]), Snapshot: snapshot, Targets: targets, Channel: channel}
}

func shellTrust(t *testing.T, ctx context.Context, f releaseFixture) provisioner.ShellTrust {
	t.Helper()
	root := policy.MetadataIdentity{Version: 1, Length: int64(len(f.root)), SHA256: policy.Digest(f.root)}
	store := policy.Store{Path: filepath.Join(t.TempDir(), "enrolled", "state.json"),
		Clock: fixtureClock{fixtureNow}, ClockPolicy: policy.ClockPolicy{Earliest: fixtureNow.Add(-time.Hour), Latest: fixtureNow.Add(3 * time.Hour)}}
	must(t, store.Enroll(ctx, policy.Test, root))
	return provisioner.ShellTrust{StagingRoot: t.TempDir(), Root: root, RootBytes: append([]byte(nil), f.root...), Host: fixtureHost, Store: store}
}

type signedService struct {
	fixtureService
	bundle    provisioner.MetadataBundle
	downloads int
}

func (s *signedService) AuthorizeTarget(context.Context, provisioner.Session, provisioner.Channel, string) (provisioner.Authorization, error) {
	return provisioner.Authorization{TargetName: target, Bundle: s.bundle}, nil
}
func (s *signedService) Download(ctx context.Context, token provisioner.Session, name string, size int64, w io.Writer) error {
	s.downloads++
	return s.fixtureService.Download(ctx, token, name, size, w)
}

func TestS05IndependentTrustSignedExpiryAndDurableRollback(t *testing.T) {
	ctx := bounded(t)
	f := newReleaseFixture(t, 1)
	rogue := newReleaseFixture(t, 2)
	trust := shellTrust(t, ctx, f)
	expiry := fixtureNow.Add(2 * time.Second)
	current := f.bundle(t, 3, 4, expiry)
	older := f.bundle(t, 2, 3, expiry)
	expired := f.bundle(t, 4, 5, fixtureNow)
	mixed := current
	mixed.Snapshot = older.Snapshot
	wrongRoot := rogue.bundle(t, 4, 5, expiry)
	wrongSignatures := wrongRoot
	wrongSignatures.Root = nil
	tampered := current
	tampered.Channel = append(append([]byte(nil), current.Channel...), ' ')
	svc := &signedService{}
	for i, tc := range []struct {
		name string
		data provisioner.MetadataBundle
		want provisioner.ErrorCode
		gets int
	}{
		{"wrong root", wrongRoot, provisioner.CodeMetadataInvalid, 0},
		{"wrong signatures with no service root", wrongSignatures, provisioner.CodeMetadataInvalid, 0},
		{"expired", expired, provisioner.CodeMetadataExpired, 0},
		{"mixed", mixed, provisioner.CodeMetadataInvalid, 0},
		{"tampered", tampered, provisioner.CodeMetadataInvalid, 0},
		// A fully valid S05 release still fails closed at publication because
		// the S05 verifier carries no authenticated release-applicability expiry:
		// the offer must be bounded by it, so missing evidence produces zero offers.
		{"valid", current, provisioner.CodeMetadataInvalid, 1},
		{"rollback roles and ordinal after restart", older, provisioner.CodeRollback, 1},
		{"rollback ordinal with newer roles", f.bundle(t, 4, 3, expiry), provisioner.CodeRollback, 1},
	} {
		t.Run(fmt.Sprintf("%d-%s", i, tc.name), func(t *testing.T) {
			svc.bundle = tc.data
			before := svc.downloads
			c, err := provisioner.New(svc, svc, trust)
			must(t, err)
			defer func() { must(t, c.Close(ctx)) }()
			authenticate(t, ctx, c, 1)
			artifact, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
			if tc.want == 0 {
				must(t, err)
				if artifact.Handoff().ValidFor != 2*time.Second {
					t.Fatal("handoff exceeds signed expiry")
				}
				must(t, artifact.Close())
			} else {
				code(t, err, tc.want)
				if artifact != nil {
					t.Fatal("invalid release produced handoff")
				}
			}
			if svc.downloads-before != tc.gets {
				t.Fatalf("transfer count = %d", svc.downloads-before)
			}
			emptyStage(t, trust.StagingRoot)
		})
	}
	state, err := trust.Store.Snapshot(ctx)
	must(t, err)
	if accepted := state.Accepted[provisioner.Stable]; accepted.Promotion != 4 || accepted.Roles.Timestamp.Version != 3 {
		t.Fatal("durable floors differ from accepted release")
	}
}
