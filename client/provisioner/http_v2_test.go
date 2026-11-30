package provisioner

import (
	"context"
	"crypto/ed25519"
	"errors"
	"net/url"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type errKeyStore struct{ err error }

func (e errKeyStore) Load(context.Context) (DeviceKey, error)   { return nil, e.err }
func (e errKeyStore) Create(context.Context) (DeviceKey, error) { return nil, e.err }

type fixedKeyStore struct{ key DeviceKey }

func (k fixedKeyStore) Load(context.Context) (DeviceKey, error)   { return k.key, nil }
func (k fixedKeyStore) Create(context.Context) (DeviceKey, error) { return k.key, nil }

type memoryKey struct{ priv ed25519.PrivateKey }

func (k memoryKey) PublicKey() ed25519.PublicKey  { return k.priv.Public().(ed25519.PublicKey) }
func (k memoryKey) Sign(b []byte) ([]byte, error) { return ed25519.Sign(k.priv, b), nil }

type errRemembered struct{ err error }

func (e errRemembered) Load(context.Context) ([]byte, error)         { return nil, e.err }
func (e errRemembered) Store(context.Context, []byte) error          { return nil }
func (e errRemembered) Rotate(context.Context, []byte, []byte) error { return nil }
func (e errRemembered) Clear(context.Context) error                  { return nil }

type clearErrRemembered struct{ errRemembered }

func (clearErrRemembered) Clear(context.Context) error {
	return errors.New("stored refresh clear failed")
}

func v2TestAuthenticator(t *testing.T, keyStore DeviceKeyStore, remembered RememberedSessionStore) *HTTPV2Authenticator {
	t.Helper()
	u, err := url.Parse("https://qa.example")
	if err != nil {
		t.Fatal(err)
	}
	auth, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{
		HTTP:       &HTTPClient{origin: u, now: time.Now},
		Issuer:     "qa.issuer",
		Audience:   "qa.audience",
		KeyStore:   keyStore,
		Remembered: remembered,
		Now:        func() time.Time { return time.Now() },
	})
	if err != nil {
		t.Fatal(err)
	}
	return auth
}

func TestHTTPV2KeyStoreErrorIsSanitized(t *testing.T) {
	secret := errors.New("device-store secret path")
	auth := v2TestAuthenticator(t, errKeyStore{secret}, errRemembered{})
	_, _, err := auth.Authenticate(context.Background(), DeviceCredential{2, 0})
	var f *Failure
	if !errors.As(err, &f) {
		t.Fatalf("not a typed failure: %v", err)
	}
	if errors.Is(err, secret) || f.Unwrap() != nil {
		t.Fatal("key-store adapter error retained as an unwrap-able cause")
	}
}

func TestHTTPV2RefreshStoreErrorIsSanitized(t *testing.T) {
	seed := make([]byte, ed25519.SeedSize)
	private := ed25519.NewKeyFromSeed(seed)
	secret := errors.New("refresh-store secret path")
	auth := v2TestAuthenticator(t, fixedKeyStore{memoryKey{private}}, errRemembered{err: secret})
	_, _, err := auth.Authenticate(context.Background(), DeviceCredential{2, 0})
	var f *Failure
	if !errors.As(err, &f) {
		t.Fatalf("not a typed failure: %v", err)
	}
	if errors.Is(err, secret) || f.Unwrap() != nil {
		t.Fatal("refresh-store adapter error retained as an unwrap-able cause")
	}
}

func TestRememberedClearFailureMarksRetirementPending(t *testing.T) {
	auth := v2TestAuthenticator(t, errKeyStore{err: errors.New("unused")}, clearErrRemembered{})
	err := auth.clearRemembered(context.Background())
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeStaging || !f.refreshClearPending {
		t.Fatalf("failed refresh clear is not fenced: %v", err)
	}
}

type failingClearCleaner struct{ err error }

func (f failingClearCleaner) Authenticate(context.Context, DeviceCredential) (Session, []Channel, error) {
	return nil, nil, nil
}
func (f failingClearCleaner) AuthenticationCommitFailed(context.Context) error { return f.err }

func TestCommitAuthCarriesRefreshClearFaultIntoClearRefresh(t *testing.T) {
	auth := failingClearCleaner{err: errors.New("refresh-store failure")}
	c := &Coordinator{auth: auth}
	err := c.commitAuth(context.Background(), &operation{generation: 1, cleaner: auth, authOwnerSet: true}, nil, nil,
		withSessionEstablished(markRefreshClearPending(failure(StageAuthenticate, CodeSessionExpired, nil))), nil)
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeSessionExpired || !f.refreshClearPending {
		t.Fatalf("correlated 302 or refresh clear fault lost: %v", err)
	}
	c.mu.Lock()
	pending := c.refreshClearPending
	c.mu.Unlock()
	if !pending {
		t.Fatal("coordinator did not record the pending refresh clear")
	}
	// Settlement retries the owned clear and surfaces a still-failing fault so
	// CANCELLED is suppressed.
	if e := c.clearRefresh(); e == nil {
		t.Fatal("failing refresh clear retry did not surface its fault")
	}
}

type recordingCleaner struct {
	calls int
	err   error
}

func (c *recordingCleaner) AuthenticationCommitFailed(context.Context) error { c.calls++; return c.err }

func TestPendingRefreshClearUsesOwningAuthenticatorAndFencesAdmission(t *testing.T) {
	wrong := &recordingCleaner{err: errors.New("wrong owner called")}
	owner := &recordingCleaner{}
	c := &Coordinator{auth: wrong, root: t.TempDir(), timeout: time.Second}
	op := &operation{generation: 1, cleaner: owner, authOwnerSet: true}
	err := c.commitAuth(context.Background(), op, nil, nil,
		markRefreshClearPending(failure(StageAuthenticate, CodeStaging, nil)), nil)
	var f *Failure
	if !errors.As(err, &f) || !f.refreshClearPending {
		t.Fatalf("pending clear state lost: %v", err)
	}
	if _, _, err := c.begin(context.Background(), 2); !errors.As(err, &f) || f.Code != CodeStaging {
		t.Fatalf("new generation admitted before retirement: %v", err)
	}
	if err := c.clearRefresh(); err != nil {
		t.Fatalf("owner clear failed: %v", err)
	}
	if owner.calls != 1 || wrong.calls != 0 {
		t.Fatalf("cleanup used wrong owner: owner=%d coordinator-auth=%d", owner.calls, wrong.calls)
	}
	c.mu.Lock()
	pending := c.refreshClearPending
	c.mu.Unlock()
	if pending {
		t.Fatal("successful owner cleanup did not retire the pending state")
	}
}

type gateCleaner struct {
	calls            atomic.Int32
	started, release chan struct{}
	once             sync.Once
}

func (c *gateCleaner) AuthenticationCommitFailed(context.Context) error {
	c.calls.Add(1)
	c.once.Do(func() { close(c.started) })
	<-c.release
	return nil
}

func TestConcurrentRefreshSettlementUsesOneClearArbiter(t *testing.T) {
	owner := &gateCleaner{started: make(chan struct{}), release: make(chan struct{})}
	c := &Coordinator{refreshClearPending: true, refreshClearOwner: owner}
	results := make(chan error, 2)
	go func() { results <- c.clearRefresh() }()
	<-owner.started
	go func() { results <- c.clearRefresh() }()
	time.Sleep(20 * time.Millisecond)
	if got := owner.calls.Load(); got != 1 {
		t.Fatalf("credential owner called %d times", got)
	}
	close(owner.release)
	for i := 0; i < 2; i++ {
		if err := <-results; err != nil {
			t.Fatalf("settlement: %v", err)
		}
	}
	if owner.calls.Load() != 1 || c.refreshClearPending {
		t.Fatal("refresh retirement did not settle once")
	}
}

func TestHTTPV2StrictJSONRejectsDuplicatesAndExcessDepth(t *testing.T) {
	var out struct {
		Error string `json:"error"`
	}
	if err := decodeStrict([]byte(`{"error":"one","error":"two"}`), &out); err == nil {
		t.Fatal("duplicate JSON member accepted")
	}
	deep := []byte(`{"a":{"b":{"c":{"d":{"e":{"f":{"g":{"h":{"i":{"j":{"k":{"l":{"m":0}}}}}}}}}}}}`)
	if err := scanStrictJSON(deep); err == nil {
		t.Fatal("JSON nesting above contract limit accepted")
	}
	if err := decodeStrict([]byte{0xef, 0xbb, 0xbf, '{', '}'}, &out); err == nil {
		t.Fatal("UTF-8 BOM accepted")
	}
}

func TestHTTPV2StrictJSONRejectsCaseVariantFields(t *testing.T) {
	var out struct {
		Error string `json:"error"`
	}
	if err := decodeStrict([]byte(`{"Error":"authentication_failed"}`), &out); err == nil {
		t.Fatal("case-variant JSON member accepted")
	}
	if err := decodeStrict([]byte(`{"error":"authentication_failed"}`), &out); err != nil {
		t.Fatalf("exact member rejected: %v", err)
	}
}

func TestValidV2SessionHonorsRememberFlag(t *testing.T) {
	now := time.Now().UTC()
	base := v2Session{
		Access:    "JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc",
		Account:   "123456789012345678",
		Device:    "acacacacacacacacacacacacacacacac",
		Grants:    []Channel{Stable},
		ExpiresAt: now.Add(time.Minute).Format("2006-01-02T15:04:05Z"),
	}
	if !validV2Session(base, now, false) {
		t.Fatal("interactive session without refresh rejected")
	}
	withRefresh := base
	withRefresh.Refresh = "KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg"
	if validV2Session(withRefresh, now, false) {
		t.Fatal("interactive accepted an unexpected refresh token")
	}
	if !validV2Session(withRefresh, now, true) {
		t.Fatal("remembered session with refresh rejected")
	}
	if validV2Session(base, now, true) {
		t.Fatal("remembered session missing refresh accepted")
	}
}

type httpV2TestClock struct{ now time.Time }

func (c httpV2TestClock) Now() time.Time { return c.now }

func TestV2ExpiryEqualityAndCompositionClockBinding(t *testing.T) {
	expiry := time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)
	stamp := expiry.Format("2006-01-02T15:04:05Z")
	if validV2Time(stamp, expiry) {
		t.Fatal("expiry equality was accepted")
	}
	if !validV2Time(stamp, expiry.Add(-time.Nanosecond)) {
		t.Fatal("unexpired time was rejected")
	}

	u, _ := url.Parse("https://qa.example")
	transport := &HTTPClient{origin: u, now: func() time.Time { return expiry.Add(-time.Hour) }}
	private := ed25519.NewKeyFromSeed(make([]byte, ed25519.SeedSize))
	auth, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{HTTP: transport, Issuer: "qa.issuer", Audience: "qa.audience",
		KeyStore: fixedKeyStore{memoryKey{private}}, Remembered: errRemembered{}})
	if err != nil {
		t.Fatal(err)
	}
	root := []byte("fixture root")
	store := policy.Store{Path: filepath.Join(t.TempDir(), "state.json"), Clock: httpV2TestClock{expiry},
		ClockPolicy: policy.ClockPolicy{Earliest: expiry.Add(-time.Hour), Latest: expiry.Add(time.Hour)}}
	trust := ShellTrust{StagingRoot: t.TempDir(), Root: policy.MetadataIdentity{Version: 1, Length: int64(len(root)), SHA256: policy.Digest(root)},
		RootBytes: root, Host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, Store: store}
	if _, err := New(transport, auth, trust); err != nil {
		t.Fatal(err)
	}
	if !auth.cfg.Now().Equal(expiry) || !transport.now().Equal(expiry) {
		t.Fatal("transport and V2 authenticator did not share the shell-qualified clock")
	}
}
