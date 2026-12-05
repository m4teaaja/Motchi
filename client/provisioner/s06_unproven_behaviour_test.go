package provisioner

import (
	"bytes"
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/json"
	"errors"
	"net/http"
	"net/url"
	"path/filepath"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

// Regressions for four behaviours that were implemented without a test that
// would fail if they were removed (S06 order H1).

// Behaviour 1: the Discord poll loop rechecks the trusted clock before every
// dispatch (http_v2.go, pollDiscord). An already-expired challenge must not
// reach the network.
func TestDiscordPollRechecksTrustedClockBeforeDispatch(t *testing.T) {
	start := time.Date(2026, 12, 5, 12, 0, 0, 0, time.UTC)
	clock := &httpV2TestClock{now: start}
	u, err := url.Parse("https://qa.example")
	if err != nil {
		t.Fatal(err)
	}
	transport := &HTTPClient{origin: u, now: func() time.Time { return clock.now }}
	posts := 0
	transport.client = &http.Client{Timeout: time.Second, Transport: v2TestRoundTrip(func(*http.Request) (*http.Response, error) {
		posts++
		return nil, errors.New("discord poll dispatched after expiry")
	})}
	key := memoryKey{ed25519.NewKeyFromSeed(make([]byte, ed25519.SeedSize))}
	auth, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{HTTP: transport, Issuer: "qa.issuer", Audience: "qa.audience",
		KeyStore: fixedKeyStore{key}, Remembered: errRemembered{}, Now: func() time.Time { return clock.now }})
	if err != nil {
		t.Fatal(err)
	}
	c := v2Challenge{ID: enc64(make([]byte, 16)), Nonce: enc64(make([]byte, 32)), State: enc64(make([]byte, 32)),
		ExpiresAt: start.Add(time.Minute).Format("2006-01-02T15:04:05Z")}
	// The trusted clock has reached the signed expiry exactly (equality is expired).
	clock.now = start.Add(time.Minute)
	// The context deadline is real monotonic time, so it cannot itself stop the poll.
	deadline := time.Now().Add(time.Minute)
	_, _, err = auth.pollDiscord(context.Background(), key, key.PublicKey(), []byte("pkce-verifier"), []byte("hwid"), false, c, deadline)
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeTimeout {
		t.Fatalf("expired challenge did not fail closed before dispatch: %v", err)
	}
	if posts != 0 {
		t.Fatalf("discord poll dispatched %d time(s) after the signed expiry", posts)
	}
}

// Behaviour 2: the tokenizer receives the redacted copy, never the original
// bytes (http_v2.go, scanStrictJSONWithTokenizer). Existing tests exercise the
// redactor directly but not this call site.
func TestStrictJSONTokenizerReceivesRedactedBytesOnly(t *testing.T) {
	const access = "JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc"
	const nested = "s06NestedRefreshSecret"
	for _, tc := range []struct {
		name   string
		raw    []byte
		secret string
	}{
		{"access token string", []byte(`{"accessToken":"` + access + `","account":"123"}`), access},
		{"refresh token object", []byte(`{"refreshToken":{"nestedKey":"` + nested + `"}}`), nested},
	} {
		t.Run(tc.name, func(t *testing.T) {
			tokenized := false
			err := scanStrictJSONWithTokenizer(tc.raw, func(got []byte) error {
				tokenized = true
				if bytes.Contains(got, []byte(tc.secret)) {
					t.Fatalf("tokenizer received the unredacted secret %q", tc.secret)
				}
				return nil
			})
			if err != nil || !tokenized {
				t.Fatalf("valid session JSON did not reach tokenization: tokenized=%v err=%v", tokenized, err)
			}
		})
	}
}

// Behaviour 4: malformed V1 password frames are rejected by the controller
// payload validator (pipe_v1.go, validateControllerPayload pSignIn branch).
func s06V1Frame(kind uint16, generation uint32, payload []byte) []byte {
	raw := make([]byte, pipeHeader+len(payload))
	copy(raw[:4], "MTSP")
	raw[4] = 1
	binary.LittleEndian.PutUint16(raw[6:8], kind)
	binary.LittleEndian.PutUint32(raw[12:16], 1)
	binary.LittleEndian.PutUint32(raw[16:20], generation)
	binary.LittleEndian.PutUint32(raw[20:24], uint32(len(payload)))
	copy(raw[pipeHeader:], payload)
	return raw
}

func s06SignInPayload(parts ...[]byte) []byte {
	return bytes.Join(parts, nil)
}

func TestPipeV1SignInPayloadValidationRejectsMalformedPasswordFrames(t *testing.T) {
	user := []byte("qa-user")
	ok := []byte("pw")
	for _, tc := range []struct {
		name    string
		payload []byte
		want    pipeFault // empty means the frame must be accepted
	}{
		{"valid frame is accepted", s06SignInPayload([]byte{byte(len(user))}, user, []byte{2, 0}, ok), ""},
		{"zero user length", []byte{0, 0, 0, 0, 0}, "invalid_field"},
		{"user length above the bound", s06SignInPayload([]byte{65}, bytes.Repeat([]byte("a"), 65), []byte{1, 0}, []byte("x")), "invalid_field"},
		{"user block shorter than declared", []byte{7, 'q', 'a', '-', 'u', 's', 'e', 0}, "bad_length"},
		{"zero password length", s06SignInPayload([]byte{byte(len(user))}, user, []byte{0, 0}), "invalid_field"},
		{"password length above the bound", s06SignInPayload([]byte{byte(len(user))}, user, []byte{0x01, 0x04}, bytes.Repeat([]byte("x"), 1025)), "invalid_field"},
		{"trailing bytes after password", s06SignInPayload([]byte{byte(len(user))}, user, []byte{2, 0}, ok, []byte("x")), "bad_length"},
		{"uppercase account is not a V1 account", s06SignInPayload([]byte{2}, []byte("QA"), []byte{2, 0}, ok), "invalid_field"},
		{"non-UTF-8 password", s06SignInPayload([]byte{byte(len(user))}, user, []byte{1, 0}, []byte{0xff}), "invalid_field"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			err := DecodePipeV1ControllerFrame(s06V1Frame(pSignIn, 1, tc.payload))
			if tc.want == "" {
				if err != nil {
					t.Fatalf("valid V1 password frame rejected: %v", err)
				}
				return
			}
			var fault pipeFault
			if !errors.As(err, &fault) || fault != tc.want {
				t.Fatalf("want %s, got %v", tc.want, err)
			}
		})
	}
}

// Behaviour 3: the metadata-only applicability preflight in releaseVerifier.Verify
// (release.go, CheckApplicable). A same-ordinal replay with a changed
// applicability expiry must be rejected before any target is returned, so the
// coordinator never reaches Download.

type s06Clock struct{ now time.Time }

func (c s06Clock) Now() time.Time { return c.now }

var s06Now = time.Date(2026, 12, 5, 12, 0, 0, 0, time.UTC)

func s06Host() policy.Host {
	return policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64",
		OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}
}

func s06Must(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

type s06Key struct {
	key    *metadata.Key
	id     string
	signer signature.Signer
}

type s06Keyring map[string][]s06Key

func s06NewKeyring(t *testing.T) s06Keyring {
	t.Helper()
	gen := func(n int) []s06Key {
		keys := make([]s06Key, n)
		for i := range keys {
			pub, private, err := ed25519.GenerateKey(rand.Reader)
			s06Must(t, err)
			key, err := metadata.KeyFromPublicKey(pub)
			s06Must(t, err)
			id, err := key.ID()
			s06Must(t, err)
			signer, err := signature.LoadSigner(private, crypto.Hash(0))
			s06Must(t, err)
			keys[i] = s06Key{key, id, signer}
		}
		return keys
	}
	return s06Keyring{"root": gen(3), "targets": gen(3), "timestamp": gen(1), "snapshot": gen(1),
		"stable": gen(1), "beta": gen(1), "dev": gen(1)}
}

func s06Encode[M metadata.Roles](t *testing.T, doc *metadata.Metadata[M], keys ...s06Key) []byte {
	t.Helper()
	for _, key := range keys {
		_, err := doc.Sign(key.signer)
		s06Must(t, err)
	}
	raw, err := doc.ToBytes(false)
	s06Must(t, err)
	return raw
}

func s06Link(version int64, raw []byte) *metadata.MetaFiles {
	sum := sha256.Sum256(raw)
	return &metadata.MetaFiles{Version: version, Length: int64(len(raw)), Hashes: metadata.Hashes{"sha256": sum[:]}}
}

type s06Repo struct {
	bundle MetadataBundle
	root   policy.MetadataIdentity
	name   string
}

// s06Repository builds a disposable signed graph with one runtime target and
// one signed applicability descriptor, mirroring the shape used by the TUF
// verification fixtures.
func s06Repository(t *testing.T, keys s06Keyring, version, ordinal int64, appExpires time.Time) s06Repo {
	t.Helper()
	payload := []byte("synthetic standalone payload for release verification")
	name := policy.Digest(payload) + ".motchi-standalone-windows-x64.exe"
	entry, err := metadata.TargetFile().FromBytes("dev/"+name, payload, "sha256")
	s06Must(t, err)
	custom, err := json.Marshal(map[string]policy.TargetCustom{"motchi": {Schema: 1, Environment: policy.Test,
		Product: "motchi", ArtifactKind: "standalone-runtime-exe", DisplayVersion: "1.0.0", Platform: "windows-x64",
		RuntimeABI: policy.RuntimeABI{Major: 1}, Profiles: []string{"standalone-dev-windows-x64"},
		Compatibility: policy.Compatibility{MinOSBuild: 22000}, Channel: policy.Dev, Promotion: ordinal,
		SourceCommit: strings.Repeat("a", 40)}})
	s06Must(t, err)
	entryCustom := json.RawMessage(custom)
	entry.Custom = &entryCustom

	rootRaw := s06Root(t, keys)
	top := metadata.Targets(s06Now.Add(time.Hour))
	top.Signed.Version = version
	top.Signed.Delegations = &metadata.Delegations{Keys: map[string]*metadata.Key{}}
	snapshot := metadata.Snapshot(s06Now.Add(time.Hour))
	snapshot.Signed.Version = version
	out := s06Repo{root: policy.MetadataIdentity{Version: 1, Length: int64(len(rootRaw)), SHA256: policy.Digest(rootRaw)}, name: name}
	out.bundle.Root = rootRaw
	for _, role := range []string{"stable", "beta", "dev"} {
		key := keys[role][0]
		top.Signed.Delegations.Keys[key.id] = key.key
		top.Signed.Delegations.Roles = append(top.Signed.Delegations.Roles, metadata.DelegatedRole{
			Name: role, KeyIDs: []string{key.id}, Threshold: 1, Terminating: true, Paths: []string{role + "/*"},
		})
		channel := metadata.Targets(s06Now.Add(time.Hour))
		channel.Signed.Version = version
		if role == "dev" {
			channel.Signed.Targets["dev/"+name] = entry
			path := "dev/" + name + ".assignment.json"
			body := []byte("disposable signed assignment fixture")
			assignmentEntry, err := metadata.TargetFile().FromBytes(path, body, "sha256")
			s06Must(t, err)
			assignment := policy.AssignmentTargetIdentity{Name: path, SHA256: policy.Digest(body), Length: int64(len(body))}
			descriptor, err := json.Marshal(map[string]policy.AssignmentTargetCustom{"motchi": {Schema: 1,
				Kind: "channel-assignment-descriptor", Environment: policy.Test, Channel: policy.Dev,
				AssignmentTarget: assignment,
				Target:           policy.TargetIdentity{Name: name, SHA256: policy.Digest(payload), Length: int64(len(payload))},
				PromotionOrdinal: ordinal, SourceCommit: strings.Repeat("a", 40),
				EvidenceSHA256:         policy.Digest([]byte("disposable evidence fixture")),
				SignedRole:             policy.SignedRole{Role: policy.Dev, Version: version},
				ApplicabilityExpiresAt: appExpires.UTC().Format("2006-01-02T15:04:05Z")}})
			s06Must(t, err)
			descriptorCustom := json.RawMessage(descriptor)
			assignmentEntry.Custom = &descriptorCustom
			channel.Signed.Targets[path] = assignmentEntry
		}
		channelRaw := s06Encode(t, channel, keys[role]...)
		if role == "dev" {
			out.bundle.Channel = channelRaw
		}
		snapshot.Signed.Meta[role+".json"] = s06Link(version, channelRaw)
	}
	out.bundle.Targets = s06Encode(t, top, keys["targets"][:2]...)
	snapshot.Signed.Meta["targets.json"] = s06Link(version, out.bundle.Targets)
	out.bundle.Snapshot = s06Encode(t, snapshot, keys["snapshot"]...)
	timestamp := metadata.Timestamp(s06Now.Add(time.Hour))
	timestamp.Signed.Version = version
	timestamp.Signed.Meta["snapshot.json"] = s06Link(version, out.bundle.Snapshot)
	out.bundle.Timestamp = s06Encode(t, timestamp, keys["timestamp"]...)
	return out
}

func s06Root(t *testing.T, keys s06Keyring) []byte {
	t.Helper()
	root := metadata.Root(s06Now.Add(48 * time.Hour))
	root.Signed.Version = 1
	for _, role := range metadata.TOP_LEVEL_ROLE_NAMES {
		roleKeys := keys[role]
		for _, key := range roleKeys {
			s06Must(t, root.Signed.AddKey(key.key, role))
		}
		if len(roleKeys) == 3 {
			root.Signed.Roles[role].Threshold = 2
		}
	}
	return s06Encode(t, root, keys["root"][:2]...)
}

// Current rejection: the shared-role identity loop in checkApplicableFloor
// (release/policy/state.go, around line 365) fires first, because the changed
// timestamp and snapshot bytes keep version 2. This test therefore does not
// isolate the applicability comparison. TestSameOrdinalApplicabilityReplayRejectedWithRoleFloorsIntact
// in release/policy does, with identical role identities.
func TestReleaseVerifierPreflightsAssignmentBeforeRuntimeFetch(t *testing.T) {
	keys := s06NewKeyring(t)
	base := s06Repository(t, keys, 2, 2, s06Now.Add(30*time.Minute))
	// Same top-level version and ordinal, but a different signed applicability
	// expiry: a replayed or altered assignment descriptor.
	changed := s06Repository(t, keys, 2, 2, s06Now.Add(31*time.Minute))
	store := policy.Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: s06Clock{now: s06Now},
		ClockPolicy: policy.ClockPolicy{Earliest: s06Now.Add(-time.Hour), Latest: s06Now.Add(48 * time.Hour), MaxRegression: 5 * time.Minute},
		Timeout:     20 * time.Second}
	ctx := context.Background()
	s06Must(t, store.Enroll(ctx, policy.Test, base.root))
	v := releaseVerifier{root: base.root, rootBytes: base.bundle.Root, store: store}
	request := func(r s06Repo) VerificationRequest {
		return VerificationRequest{TargetName: r.name, Bundle: r.bundle, Host: s06Host(), Now: s06Now, RequireApplicability: true}
	}
	accepted, err := v.Verify(ctx, request(base))
	if err != nil {
		t.Fatalf("fixture baseline did not verify, so the rejection below would prove nothing: %v", err)
	}
	if _, err := accepted.Commit(ctx); err != nil {
		t.Fatalf("fixture baseline did not commit: %v", err)
	}
	target, err := v.Verify(ctx, request(changed))
	if target != nil || !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("same-ordinal applicability replay was not rejected by the preflight: target=%v err=%v", target, err)
	}
}
