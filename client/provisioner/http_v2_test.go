package provisioner

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"os"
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
	err := c.commitAuth(context.Background(), &operation{generation: 1, cleaner: auth}, nil, nil,
		withSessionEstablished(markRefreshClearPending(failure(StageAuthenticate, CodeSessionExpired, nil))), nil)
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeSessionExpired || !f.refreshClearPending {
		t.Fatalf("correlated 302 or refresh clear fault lost: %v", err)
	}
	c.mu.Lock()
	pending := c.refresh != nil
	c.mu.Unlock()
	if !pending {
		t.Fatal("coordinator did not record the pending refresh clear")
	}
	// Settlement retries the owned clear and surfaces a still-failing fault so
	// CANCELLED is suppressed.
	if e := c.clearRefresh(context.Background()); e == nil {
		t.Fatal("failing refresh clear retry did not surface its fault")
	}
}

type recordingCleaner struct {
	calls int
	err   error
	auth  authFunc
}

func (c *recordingCleaner) AuthenticationCommitFailed(context.Context) error { c.calls++; return c.err }
func (c *recordingCleaner) Authenticate(ctx context.Context, cred DeviceCredential) (Session, []Channel, error) {
	if c.auth != nil {
		return c.auth(ctx, cred)
	}
	return nil, nil, errors.New("test authenticator unused")
}

func TestPendingRefreshClearUsesOwningAuthenticatorAndFencesAdmission(t *testing.T) {
	wrong := &recordingCleaner{err: errors.New("wrong owner called")}
	owner := &recordingCleaner{}
	c := &Coordinator{auth: wrong, root: t.TempDir(), timeout: time.Second}
	op := &operation{generation: 1, cleaner: owner}
	err := c.commitAuth(context.Background(), op, nil, nil,
		markRefreshClearPending(failure(StageAuthenticate, CodeStaging, nil)), nil)
	var f *Failure
	if !errors.As(err, &f) || !f.refreshClearPending {
		t.Fatalf("pending clear state lost: %v", err)
	}
	if _, _, err := c.begin(context.Background(), 2, nil); !errors.As(err, &f) || f.Code != CodeStaging {
		t.Fatalf("new generation admitted before retirement: %v", err)
	}
	if err := c.clearRefresh(context.Background()); err != nil {
		t.Fatalf("owner clear failed: %v", err)
	}
	if owner.calls != 1 || wrong.calls != 0 {
		t.Fatalf("cleanup used wrong owner: owner=%d coordinator-auth=%d", owner.calls, wrong.calls)
	}
	c.mu.Lock()
	pending := c.refresh != nil
	c.mu.Unlock()
	if pending {
		t.Fatal("successful owner cleanup did not retire the pending state")
	}
}

func TestCloseRetainsStageAndLeaseUntilPipeRetires(t *testing.T) {
	root := t.TempDir()
	dir := filepath.Join(root, "stage")
	if err := os.Mkdir(dir, 0700); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "runtime.part")
	f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = f.Close() })
	var released atomic.Int32
	c := &Coordinator{root: root}
	done := make(chan struct{})
	if err := c.bindPipe(&pipeRun{stop: func() {}, done: done}); err != nil {
		t.Fatal(err)
	}
	c.staged, c.lease = &stagedFile{dir: dir, path: path, file: f}, func() error { released.Add(1); return nil }
	ctx, cancel := context.WithTimeout(context.Background(), 25*time.Millisecond)
	defer cancel()
	if err := c.Close(ctx); err == nil {
		t.Fatal("Close returned while consume still owned staging custody")
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatalf("stage was released before consume retirement: %v", err)
	}
	if released.Load() != 0 {
		t.Fatal("profile lease released while consume custody was unproven")
	}
	close(done)
	drain, stop := context.WithTimeout(context.Background(), time.Second)
	defer stop()
	if err := c.Close(drain); err != nil {
		t.Fatalf("Close after proven Pipe retirement: %v", err)
	}
	if _, err := os.Stat(dir); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("proven retirement did not remove the stage: %v", err)
	}
	if released.Load() != 1 {
		t.Fatal("proven retirement must release the profile lease once")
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
	c := &Coordinator{refresh: &refreshRetirement{owner: owner}}
	results := make(chan error, 2)
	go func() { results <- c.clearRefresh(context.Background()) }()
	<-owner.started
	go func() { results <- c.clearRefresh(context.Background()) }()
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
	if owner.calls.Load() != 1 || c.refresh != nil {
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
		Access:    []byte("JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc"),
		Account:   "123456789012345678",
		Device:    "acacacacacacacacacacacacacacacac",
		Grants:    []Channel{Stable},
		ExpiresAt: now.Add(time.Minute).Format("2006-01-02T15:04:05Z"),
	}
	if !validV2Session(base, now, false) {
		t.Fatal("interactive session without refresh rejected")
	}
	withRefresh := base
	withRefresh.Refresh = []byte("KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCg")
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

func TestMutableSessionTokenWireDecode(t *testing.T) {
	now := time.Now().UTC()
	encoded := enc64(bytes.Repeat([]byte{7}, 32))
	raw, _ := json.Marshal(struct {
		Access    string    `json:"accessToken"`
		Refresh   string    `json:"refreshToken"`
		Account   string    `json:"account"`
		Device    string    `json:"device"`
		Grants    []Channel `json:"entitlements"`
		ExpiresAt string    `json:"expiresAt"`
	}{encoded, encoded, "123", "acacacacacacacacacacacacacacacac", []Channel{Stable}, now.Add(time.Hour).Format("2006-01-02T15:04:05Z")})
	var got v2Session
	if err := decodeStrict(raw, &got); err != nil {
		t.Fatalf("decode mutable session: %v", err)
	}
	if !bytes.Equal(got.Access, []byte(encoded)) || !validV2Session(got, now, true) {
		t.Fatal("mutable session token fields did not decode as expected")
	}
}

func TestDec64BytesRequiresExactCanonicalInputLength(t *testing.T) {
	valid := bytes.Repeat([]byte{7}, 32)
	encoded := []byte(enc64(valid))
	got, err := dec64Bytes(encoded, len(valid))
	if err != nil || !bytes.Equal(got, valid) {
		t.Fatalf("canonical token round trip failed: got=%x err=%v", got, err)
	}
	wipe(got)

	badTail := append([]byte(nil), encoded...)
	const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
	lastIndex := -1
	for i := 0; i < len(alphabet); i++ {
		if alphabet[i] == badTail[len(badTail)-1] {
			lastIndex = i
			break
		}
	}
	if lastIndex < 0 {
		t.Fatal("fixture ended with a non-base64url character")
	}
	badTail[len(badTail)-1] = alphabet[(lastIndex&^3)|1]
	for _, tc := range []struct {
		name string
		data []byte
	}{
		{"overlong alphabet-only", bytes.Repeat([]byte{'A'}, len(encoded)+4096)},
		{"wrong length", encoded[:len(encoded)-1]},
		{"nonzero unused trailing bits", badTail},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if decoded, err := dec64Bytes(tc.data, 32); err == nil {
				wipe(decoded)
				t.Fatal("noncanonical token encoding was accepted")
			}
		})
	}
	if n := base64.RawURLEncoding.EncodedLen(32); n != len(encoded) {
		t.Fatalf("unexpected fixture length %d, want %d", len(encoded), n)
	}
}

func TestStrictJSONScanRedactsSessionTokensBeforeDecoderTokens(t *testing.T) {
	access := "JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc"
	refresh := "QkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkI"
	raw := []byte(`{"accessToken":"` + access + `","refreshToken":"` + refresh + `","account":"123"}`)
	safe := redactSessionTokensForStrictScan(raw)
	defer wipe(safe)
	if bytes.Contains(safe, []byte(access)) || bytes.Contains(safe, []byte(refresh)) {
		t.Fatal("token strings remain in the byte copy passed to Decoder.Token")
	}
	escapedKey := []byte(`{"access\u0054oken":"` + access + `"}`)
	escapedSafe := redactSessionTokensForStrictScan(escapedKey)
	defer wipe(escapedSafe)
	if bytes.Contains(escapedSafe, []byte(access)) {
		t.Fatal("token under escaped JSON member name remains in scan copy")
	}
	for _, tc := range []struct {
		name  string
		raw   []byte
		value []byte
	}{
		{"case variant access", []byte(`{"AccessToken":"` + access + `"}`), []byte(access)},
		{"case variant refresh", []byte(`{"REFRESHTOKEN":"` + refresh + `"}`), []byte(refresh)},
		{"escaped case variant", []byte(`{"Refresh\u0054OKEN":"` + refresh + `"}`), []byte(refresh)},
	} {
		t.Run(tc.name, func(t *testing.T) {
			safe := redactSessionTokensForStrictScan(tc.raw)
			defer wipe(safe)
			if bytes.Contains(safe, tc.value) {
				t.Fatal("token remains in scan copy passed to Decoder.Token")
			}
			if err := scanStrictJSON(tc.raw); err != nil {
				t.Fatalf("case-variant token field failed structural scan: %v", err)
			}
		})
	}
	numeric := []byte(`{"accessToken":123456789012345678901234567890}`)
	numericSafe := redactSessionTokensForStrictScan(numeric)
	defer wipe(numericSafe)
	if bytes.Contains(numericSafe, []byte("123456789012345678901234567890")) {
		t.Fatal("numeric token bytes remain in scan copy passed to Decoder.Token")
	}
	if err := scanStrictJSON(numeric); err != nil {
		t.Fatalf("numeric token value failed structural scan: %v", err)
	}
	var invalidType v2Session
	if err := decodeStrict(numeric, &invalidType); err == nil {
		t.Fatal("numeric access token was accepted by the session decoder")
	}
	for _, tc := range []struct {
		name    string
		raw     []byte
		secrets [][]byte
	}{
		{
			name: "nested object key and string value",
			raw:  []byte(`{"accessToken":{"secretObjectKey_01":"secretNestedValue_02","anotherSecretKey_04":"anotherSecretValue_05"}}`),
			secrets: [][]byte{
				[]byte("secretObjectKey_01"),
				[]byte("secretNestedValue_02"),
				[]byte("anotherSecretKey_04"),
				[]byte("anotherSecretValue_05"),
			},
		},
		{
			name: "nested numeric object value",
			raw:  []byte(`{"refreshToken":{"value":987654321098765432109876543210}}`),
			secrets: [][]byte{
				[]byte("987654321098765432109876543210"),
			},
		},
		{
			name: "nested numeric array element",
			raw:  []byte(`{"accessToken":[{"value":"nestedArrayString_03"},123456789012345678901234567890]}`),
			secrets: [][]byte{
				[]byte("nestedArrayString_03"),
				[]byte("123456789012345678901234567890"),
			},
		},
	} {
		t.Run(tc.name, func(t *testing.T) {
			safe := redactSessionTokensForStrictScan(tc.raw)
			defer wipe(safe)
			for _, secret := range tc.secrets {
				if bytes.Contains(safe, secret) {
					t.Fatalf("secret %q remains in nested token scan copy", secret)
				}
			}
			if err := scanStrictJSON(tc.raw); err != nil {
				t.Fatalf("nested token value failed structural scan: %v", err)
			}
			var invalidType v2Session
			if err := decodeStrict(tc.raw, &invalidType); err == nil {
				t.Fatal("non-string nested token value was accepted by the session decoder")
			}
		})
	}
	if err := scanStrictJSON([]byte(`{"accessToken":{"duplicate":"first","duplicate":"second"}}`)); err == nil {
		t.Fatal("duplicate keys inside a malformed token object were accepted")
	}
	if err := scanStrictJSON([]byte(`{"accessToken":{"duplicate":"first","d\u0075plicate":"second"}}`)); err == nil {
		t.Fatal("escaped duplicate keys inside a malformed token object were accepted")
	}
	if err := scanStrictJSON(raw); err != nil {
		t.Fatalf("valid session JSON failed strict scan: %v", err)
	}
	if !validSessionWireShape([]byte(`{"entitlements":[],"refreshToken":"`+refresh+`"}`), true) {
		t.Fatal("valid refresh token shape was rejected")
	}
	if validSessionWireShape([]byte(`{"entitlements":[],"refreshToken":""}`), true) {
		t.Fatal("empty refresh token shape was accepted")
	}
}

func TestStrictJSONScanRejectsMalformedNestedTokenBeforeTokenization(t *testing.T) {
	raw := []byte(`{"accessToken":{"secret":"original-secret-value","broken\u12":"x"}}`)
	if json.Valid(raw) {
		t.Fatal("malformed unicode escape fixture is unexpectedly valid JSON")
	}

	safe := redactSessionTokensForStrictScan(raw)
	defer wipe(safe)
	if !bytes.Equal(safe, raw) {
		t.Fatal("redactor rewrote malformed JSON")
	}

	tokenized := false
	err := scanStrictJSONWithTokenizer(raw, func(got []byte) error {
		tokenized = true
		if bytes.Contains(got, []byte("original-secret-value")) {
			t.Fatal("original secret reached JSON tokenization")
		}
		return nil
	})
	if err == nil {
		t.Fatal("strict scan accepted malformed JSON")
	}
	if tokenized {
		t.Fatal("JSON tokenization ran for malformed input")
	}
	if err := scanStrictJSON(raw); err == nil {
		t.Fatal("strict scan accepted malformed JSON")
	}
}

func TestStrictJSONRejectsUnpairedSurrogateEscapes(t *testing.T) {
	for _, tc := range []struct {
		name string
		raw  []byte
	}{
		{name: "high", raw: []byte(`{"accessToken":{"secret":"original-secret-value","value":"\uD800"}}`)},
		{name: "low", raw: []byte(`{"accessToken":{"secret":"original-secret-value","value":"\uDC00"}}`)},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if !json.Valid(tc.raw) {
				t.Fatal("surrogate escape fixture is unexpectedly invalid to encoding/json")
			}
			safe := redactSessionTokensForStrictScan(tc.raw)
			defer wipe(safe)
			if !bytes.Equal(safe, tc.raw) {
				t.Fatal("redactor rewrote unpaired surrogate input")
			}

			tokenized := false
			err := scanStrictJSONWithTokenizer(tc.raw, func([]byte) error {
				tokenized = true
				return nil
			})
			if err == nil {
				t.Fatal("strict scan accepted an unpaired surrogate escape")
			}
			if tokenized {
				t.Fatal("JSON tokenization ran for unpaired surrogate input")
			}
			if err := scanStrictJSON(tc.raw); err == nil {
				t.Fatal("strict scan accepted an unpaired surrogate escape")
			}
			var decoded struct {
				Value string `json:"value"`
			}
			if err := decodeStrict([]byte(`{"value":"\uD800"}`), &decoded); err == nil {
				t.Fatal("strict decoder accepted an unpaired surrogate escape")
			}
		})
	}
}

func TestStrictJSONAcceptsPairedSurrogatesAndPreservesRedactionAndDuplicates(t *testing.T) {
	raw := []byte(`{"accessToken":{"secret":"original-secret-value"},"value":"\uD83D\uDE00"}`)
	if !json.Valid(raw) {
		t.Fatal("valid surrogate pair fixture is unexpectedly invalid JSON")
	}
	if err := scanStrictJSON(raw); err != nil {
		t.Fatalf("strict scan rejected a valid surrogate pair: %v", err)
	}
	safe := redactSessionTokensForStrictScan(raw)
	defer wipe(safe)
	if bytes.Contains(safe, []byte("original-secret-value")) {
		t.Fatal("nested token redaction stopped protecting secret bytes")
	}
	if !bytes.Contains(safe, []byte(`\uD83D\uDE00`)) {
		t.Fatal("redactor changed the valid surrogate pair")
	}
	var decoded struct {
		Value string `json:"value"`
	}
	if err := decodeStrict([]byte(`{"value":"\uD83D\uDE00"}`), &decoded); err != nil {
		t.Fatalf("strict decoder rejected a valid surrogate pair: %v", err)
	}
	if decoded.Value != "\U0001F600" {
		t.Fatalf("strict decoder produced %q for valid surrogate pair", decoded.Value)
	}
	duplicate := []byte(`{"key":"\uD83D\uDE00","key":1}`)
	if err := scanStrictJSON(duplicate); err == nil {
		t.Fatal("strict scan stopped rejecting duplicate keys")
	}
}

func TestDigestJSONKeyMalformedInputDoesNotPanic(t *testing.T) {
	for _, raw := range [][]byte{
		nil,
		[]byte(`"`),
		[]byte(`"\\`),
		[]byte(`"\u`),
		[]byte(`"\u1"`),
		[]byte(`"\u12"`),
		[]byte(`"\u123"`),
	} {
		_ = digestJSONKey(raw)
	}
}

type composedSessionAuthenticator struct {
	auth *HTTPV2Authenticator
	data v2Session
}

func (a composedSessionAuthenticator) Authenticate(ctx context.Context, _ DeviceCredential) (Session, []Channel, error) {
	return a.auth.acceptSession(ctx, a.data, false, false, nil)
}
func (a composedSessionAuthenticator) AuthenticationCommitFailed(ctx context.Context) error {
	return a.auth.AuthenticationCommitFailed(ctx)
}

func TestComposedV2ProvisionUsesSixDeliveryUnits(t *testing.T) {
	now := time.Now().UTC().Truncate(time.Second)
	payload := []byte("owned fixture runtime")
	target := policy.Digest(payload) + ".runtime.exe"
	access := []byte(enc64(bytes.Repeat([]byte{7}, 32)))
	me := v2Me{Account: "123", Device: "acacacacacacacacacacacacacacacac", Grants: []Channel{Stable}, ExpiresAt: now.Add(time.Hour).Format("2006-01-02T15:04:05Z")}
	u, _ := url.Parse("https://qa.example")
	transport := &HTTPClient{origin: u, now: func() time.Time { return now }, client: &http.Client{Timeout: time.Second}}
	var deliveryUnits atomic.Int32
	var meCalls atomic.Int32
	transport.client.Transport = v2TestRoundTrip(func(r *http.Request) (*http.Response, error) {
		switch r.URL.Path {
		case "/v2/me":
			meCalls.Add(1)
			deliveryUnits.Add(1)
			return v2TestResponse(http.StatusOK, me)
		case "/v1/releases/metadata/timestamp.json":
			deliveryUnits.Add(1)
			return v2FixtureMetadataResponse(`{"signed":{"meta":{"snapshot.json":{"version":1}}}}`)
		case "/v1/releases/metadata/1.snapshot.json":
			deliveryUnits.Add(1)
			return v2FixtureMetadataResponse(`{"signed":{"meta":{"targets.json":{"version":1},"stable.json":{"version":1}}}}`)
		case "/v1/releases/metadata/1.targets.json", "/v1/releases/metadata/1.stable.json":
			deliveryUnits.Add(1)
			return v2FixtureMetadataResponse(`{"signed":{"targets":{}}}`)
		case "/v1/releases/targets/" + target:
			deliveryUnits.Add(1)
			h := http.Header{}
			h.Set("X-Request-ID", "0123456789abcdef0123456789abcdef")
			h.Set("Cache-Control", "no-store")
			h.Set("X-Content-Type-Options", "nosniff")
			h.Set("Content-Type", "application/octet-stream")
			return &http.Response{StatusCode: http.StatusOK, Header: h, Body: io.NopCloser(bytes.NewReader(payload)), ContentLength: int64(len(payload))}, nil
		case "/v2/sessions/current":
			return v2TestResponse(http.StatusNoContent, nil)
		default:
			return nil, errors.New("unexpected composed V2 request")
		}
	})
	key := ed25519.NewKeyFromSeed(make([]byte, ed25519.SeedSize))
	v2, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{HTTP: transport, Issuer: "qa.issuer", Audience: "qa.audience",
		KeyStore: fixedKeyStore{memoryKey{key}}, Remembered: errRemembered{}})
	if err != nil {
		t.Fatal(err)
	}
	verifier := pipeTestVerifier{target: target, bytes: payload, expiry: now.Add(time.Hour)}
	host := policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatalf("resolve isolated staging root: %v", err)
	}
	c, err := NewFixture(transport, composedSessionAuthenticator{auth: v2, data: v2Session{
		Access: access, Account: me.Account, Device: me.Device, Grants: append([]Channel(nil), me.Grants...), ExpiresAt: me.ExpiresAt,
	}}, verifier, host, root, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	if grants, err := c.Authenticate(ctx, 1, DeviceCredential{2, 0}, NewEvents()); err != nil || len(grants) != 1 || grants[0] != Stable {
		t.Fatalf("V2 authentication did not preserve current local grants: grants=%v err=%v", grants, err)
	}
	artifact, err := c.ProvisionV2(ctx, 2, Stable, target, NewEvents())
	if err != nil {
		var f *Failure
		if errors.As(err, &f) {
			t.Fatalf("composed V2 provisioning: stage=%d code=%d units=%d me=%d root=%q cause=%v err=%v",
				f.Stage, f.Code, deliveryUnits.Load(), meCalls.Load(), root, f.Unwrap(), err)
		}
		t.Fatalf("composed V2 provisioning: stage/code unavailable units=%d me=%d root=%q err=%v",
			deliveryUnits.Load(), meCalls.Load(), root, err)
	}
	if err := artifact.Close(); err != nil {
		t.Fatal(err)
	}
	if got := meCalls.Load(); got != 1 {
		t.Fatalf("composed V2 flow requested /v2/me %d times, want one", got)
	}
	if got := deliveryUnits.Load(); got != 6 {
		t.Fatalf("composed V2 flow used %d delivery units, want six", got)
	}
}

type countingBody struct {
	reader *bytes.Reader
	read   int
}

func (b *countingBody) Read(p []byte) (int, error) {
	n, err := b.reader.Read(p)
	b.read += n
	return n, err
}
func (*countingBody) Close() error { return nil }

func TestRawV2ErrorBodyIsBoundedBeforeRead(t *testing.T) {
	for _, knownLength := range []bool{true, false} {
		t.Run(map[bool]string{true: "content-length", false: "unknown-length"}[knownLength], func(t *testing.T) {
			body := &countingBody{reader: bytes.NewReader(bytes.Repeat([]byte{'x'}, maxErrorBytes+1))}
			u, _ := url.Parse("https://qa.example")
			h := http.Header{}
			h.Set("X-Request-ID", "0123456789abcdef0123456789abcdef")
			h.Set("Cache-Control", "no-store")
			h.Set("X-Content-Type-Options", "nosniff")
			length := int64(-1)
			if knownLength {
				length = maxErrorBytes + 1
			}
			client := &HTTPClient{origin: u, client: &http.Client{Timeout: time.Second, Transport: v2TestRoundTrip(func(*http.Request) (*http.Response, error) {
				return &http.Response{StatusCode: http.StatusInternalServerError, Header: h, Body: body, ContentLength: length}, nil
			})}}
			auth := &HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: client}}
			_, _, _, err := auth.rawV2(context.Background(), http.MethodGet, "/v2/me", nil, nil, []int{http.StatusOK})
			var f *Failure
			if !errors.As(err, &f) || f.Code != CodeResponseTooLarge {
				if f != nil {
					t.Fatalf("expected bounded error response, got code=%d err=%v", f.Code, err)
				}
				t.Fatalf("expected bounded error response, got %v", err)
			}
			wantRead := 0
			if !knownLength {
				wantRead = maxErrorBytes + 1
			}
			if body.read != wantRead {
				t.Fatalf("error body read %d bytes, want %d", body.read, wantRead)
			}
		})
	}
}

func TestUnexpectedSuccessStatusUsesErrorResponseLimit(t *testing.T) {
	body := &countingBody{reader: bytes.NewReader(bytes.Repeat([]byte{'x'}, maxErrorBytes+1))}
	u, _ := url.Parse("https://qa.example")
	h := http.Header{"X-Request-Id": {"0123456789abcdef0123456789abcdef"}, "Cache-Control": {"no-store"}, "X-Content-Type-Options": {"nosniff"}}
	client := &HTTPClient{origin: u, client: &http.Client{Timeout: time.Second, Transport: v2TestRoundTrip(func(*http.Request) (*http.Response, error) {
		return &http.Response{StatusCode: http.StatusOK, Header: h, Body: body, ContentLength: -1}, nil
	})}}
	auth := &HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: client}}
	_, _, _, err := auth.rawV2(context.Background(), http.MethodPost, "/v2/device/challenges", nil, nil, []int{http.StatusCreated})
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeResponseTooLarge {
		t.Fatalf("unexpected success status was not bounded as an error: %v", err)
	}
	if body.read != maxErrorBytes+1 {
		t.Fatalf("unexpected success status read %d bytes, want %d", body.read, maxErrorBytes+1)
	}
}

type deadlineBody struct{ ctx context.Context }

func (b deadlineBody) Read([]byte) (int, error) { <-b.ctx.Done(); return 0, io.EOF }
func (deadlineBody) Close() error               { return nil }

func TestHTTPExchangeRejectsSuccessAfterRequestDeadline(t *testing.T) {
	u, _ := url.Parse("https://qa.example")
	client := &HTTPClient{origin: u}
	client.client = &http.Client{Timeout: 10 * time.Millisecond, Transport: v2TestRoundTrip(func(r *http.Request) (*http.Response, error) {
		return &http.Response{StatusCode: http.StatusOK, Header: http.Header{}, Body: deadlineBody{ctx: r.Context()}, ContentLength: -1}, nil
	})}
	err := client.exchange(context.Background(), http.MethodGet, "/test", nil, nil, func(r *http.Response) error {
		data, err := readBody(r, maxJSONBytes)
		wipe(data)
		return err
	})
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeTimeout {
		t.Fatalf("deadline crossed by successful consume was accepted: %v", err)
	}
}

type cancelBody struct{ cancel context.CancelFunc }

func (b cancelBody) Read([]byte) (int, error) { b.cancel(); return 0, io.EOF }
func (cancelBody) Close() error               { return nil }

func TestHTTPExchangePreservesParentCancellationAfterSuccessfulConsume(t *testing.T) {
	u, _ := url.Parse("https://qa.example")
	client := &HTTPClient{origin: u}
	client.client = &http.Client{Timeout: time.Second}
	ctx, cancel := context.WithCancel(context.Background())
	client.client.Transport = v2TestRoundTrip(func(r *http.Request) (*http.Response, error) {
		return &http.Response{StatusCode: http.StatusOK, Header: http.Header{}, Body: cancelBody{cancel: cancel}, ContentLength: -1}, nil
	})
	err := client.exchange(ctx, http.MethodGet, "/test", nil, nil, func(r *http.Response) error {
		data, err := readBody(r, maxJSONBytes)
		wipe(data)
		return err
	})
	var f *Failure
	if !errors.As(err, &f) || f.Code != CodeCancelled {
		t.Fatalf("parent cancellation after successful consume was lost: %v", err)
	}
}

func TestInvalidSessionWipesMutableTokenBuffers(t *testing.T) {
	access := []byte("not-an-encoded-access-token")
	refresh := []byte("not-an-encoded-refresh-token")
	u, _ := url.Parse("https://qa.example")
	auth := &HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: &HTTPClient{origin: u}, Now: time.Now}}
	_, _, err := auth.acceptSession(context.Background(), v2Session{Access: access, Refresh: refresh}, true, false, nil)
	if err == nil {
		t.Fatal("invalid session was accepted")
	}
	if !bytes.Equal(access, make([]byte, len(access))) || !bytes.Equal(refresh, make([]byte, len(refresh))) {
		t.Fatal("invalid session retained mutable token bytes")
	}
}

func TestDistinctBrowserConfirmationRetriesCodeCollision(t *testing.T) {
	random := bytes.NewReader(append(bytes.Repeat([]byte{0}, 24), bytes.Repeat([]byte{1}, 12)...))
	start := bytes.Repeat([]byte{'0'}, 12)
	confirm, err := distinctBrowserConfirmation(random, start)
	if err != nil {
		t.Fatal(err)
	}
	defer wipe(confirm)
	if bytes.Equal(start, confirm) || !bytes.Equal(confirm, bytes.Repeat([]byte{'1'}, 12)) {
		t.Fatalf("collision replacement did not produce the next code: %q", confirm)
	}
}

func v2FixtureMetadataResponse(body string) (*http.Response, error) {
	h := http.Header{}
	h.Set("X-Request-ID", "0123456789abcdef0123456789abcdef")
	h.Set("Cache-Control", "no-store")
	h.Set("X-Content-Type-Options", "nosniff")
	h.Set("Content-Type", "application/json")
	b := []byte(body)
	return &http.Response{StatusCode: http.StatusOK, Header: h, Body: io.NopCloser(bytes.NewReader(b)), ContentLength: int64(len(b))}, nil
}

func TestV2SuccessWireShapeRequiresEntitlementArrayAndExactRefreshPresence(t *testing.T) {
	cases := []struct {
		name     string
		raw      string
		remember bool
		want     bool
	}{
		{"missing entitlements", `{"refreshToken":"x"}`, true, false},
		{"null entitlements", `{"entitlements":null,"refreshToken":"x"}`, true, false},
		{"object entitlements", `{"entitlements":{},"refreshToken":"x"}`, true, false},
		{"refresh absent when remembered", `{"entitlements":[]}`, true, false},
		{"refresh null when remembered", `{"entitlements":[],"refreshToken":null}`, true, false},
		{"refresh empty when remembered", `{"entitlements":[],"refreshToken":""}`, true, false},
		{"refresh explicit null on opt out", `{"entitlements":[],"refreshToken":null}`, false, false},
		{"refresh explicit empty on opt out", `{"entitlements":[],"refreshToken":""}`, false, false},
		{"valid remembered shape", `{"entitlements":[],"refreshToken":"opaque"}`, true, true},
		{"valid opt out shape", `{"entitlements":[]}`, false, true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := validSessionWireShape([]byte(tc.raw), tc.remember); got != tc.want {
				t.Fatalf("validSessionWireShape()=%v, want %v", got, tc.want)
			}
		})
	}
	for _, raw := range []string{`{}`, `{"entitlements":null}`, `{"entitlements":{}}`} {
		if validMeWireShape([]byte(raw)) {
			t.Fatalf("/v2/me accepted malformed entitlements: %s", raw)
		}
	}
}

func TestV2SuccessDecodersRejectMalformedWireFieldsAtCallSites(t *testing.T) {
	now := time.Now().UTC()
	responseBody := ""
	responseStatus := 200
	u, _ := url.Parse("https://qa.example")
	httpClient := &HTTPClient{origin: u, client: &http.Client{Timeout: time.Second, Transport: v2TestRoundTrip(func(*http.Request) (*http.Response, error) {
		h := http.Header{"X-Request-Id": {"0123456789abcdef0123456789abcdef"}, "Cache-Control": {"no-store"}, "X-Content-Type-Options": {"nosniff"}, "Content-Type": {"application/json"}}
		return &http.Response{StatusCode: responseStatus, Header: h, Body: io.NopCloser(bytes.NewBufferString(responseBody)), ContentLength: int64(len(responseBody))}, nil
	})}}
	auth := &HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: httpClient, Now: func() time.Time { return now }}}
	for _, raw := range []string{`{}`, `{"entitlements":null}`, `{"entitlements":{}}`} {
		responseBody = raw
		var me v2Me
		err := auth.v2Request(context.Background(), http.MethodGet, "/v2/me", Session("JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc"), nil, 200, &me, false)
		var f *Failure
		if !errors.As(err, &f) || f.Code != CodeProtocolViolation {
			t.Fatalf("/v2/me malformed entitlements %s returned code %v: %v", raw, f, err)
		}
	}
	for _, raw := range []string{
		`{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":[],"expiresAt":"2030-01-01T00:00:00Z","refreshToken":null}`,
		`{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":[],"expiresAt":"2030-01-01T00:00:00Z","refreshToken":""}`,
	} {
		responseBody = raw
		var session v2Session
		if err := auth.v2Request(context.Background(), http.MethodPost, "/v2/sessions/refresh", nil, nil, 200, &session, true); err == nil {
			t.Fatalf("refresh decoder accepted malformed refreshToken: %s", raw)
		}
	}
	responseStatus = 201
	for _, raw := range []string{
		`{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":[],"expiresAt":"2030-01-01T00:00:00Z","refreshToken":null}`,
		`{"accessToken":"JycnJycnJycnJycnJycnJycnJycnJycnJycnJycnJyc","account":"123456789012345678","device":"acacacacacacacacacacacacacacacac","entitlements":[],"expiresAt":"2030-01-01T00:00:00Z","refreshToken":""}`,
	} {
		responseBody = raw
		var session v2Session
		if _, _, err := auth.v2DiscordPoll(context.Background(), map[string]any{"pkceVerifier": "fixture"}, false, &session); err == nil {
			t.Fatalf("opt-out exchange accepted explicit refreshToken: %s", raw)
		}
	}
}

type httpV2TestClock struct{ now time.Time }

func (c *httpV2TestClock) Now() time.Time { return c.now }

type v2TestRoundTrip func(*http.Request) (*http.Response, error)

func (f v2TestRoundTrip) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

func v2TestResponse(status int, value any) (*http.Response, error) {
	h := http.Header{}
	h.Set("X-Request-ID", "0123456789abcdef0123456789abcdef")
	h.Set("Cache-Control", "no-store")
	h.Set("X-Content-Type-Options", "nosniff")
	var body []byte
	if value != nil {
		h.Set("Content-Type", "application/json")
		var err error
		body, err = json.Marshal(value)
		if err != nil {
			return nil, err
		}
	}
	return &http.Response{StatusCode: status, Header: h, Body: io.NopCloser(bytes.NewReader(body)), ContentLength: int64(len(body))}, nil
}

func enrollV2TestTrust(t *testing.T, clock *httpV2TestClock) ShellTrust {
	t.Helper()
	root := []byte("fixture root")
	store := policy.Store{
		Path: filepath.Join(t.TempDir(), "enrolled", "state.json"), Clock: clock,
		ClockPolicy: policy.ClockPolicy{Earliest: clock.now.Add(-time.Hour), Latest: clock.now.Add(time.Hour), MaxRegression: time.Minute},
	}
	trust := ShellTrust{StagingRoot: t.TempDir(), Root: policy.MetadataIdentity{Version: 1, Length: int64(len(root)), SHA256: policy.Digest(root)},
		RootBytes: root, Host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1}, Store: store}
	if err := store.Enroll(context.Background(), trust.Host.Environment, trust.Root); err != nil {
		t.Fatal(err)
	}
	return trust
}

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
	clock := &httpV2TestClock{now: expiry}
	trust := enrollV2TestTrust(t, clock)
	clock.now = expiry.Add(-time.Second)
	me := v2Me{Account: "123", Device: "acacacacacacacacacacacacacacacac", Grants: []Channel{Stable}, ExpiresAt: stamp}
	var meCalls, metadataCalls int
	transport.client = &http.Client{Timeout: time.Second, Transport: v2TestRoundTrip(func(r *http.Request) (*http.Response, error) {
		if r.URL.Path == "/v2/me" {
			meCalls++
			return v2TestResponse(http.StatusOK, me)
		}
		metadataCalls++
		return nil, errors.New("metadata must not be requested after invalid /v2/me")
	})}
	if _, err := New(transport, auth, trust); err != nil {
		t.Fatal(err)
	}
	if auth.cfg.TrustedNow == nil || auth.cfg.Now == nil || transport.now == nil {
		t.Fatal("transport and V2 authenticator were not rebound to a shell-qualified clock")
	}
	if now, err := auth.expiryNow(); err != nil || !now.Equal(expiry) || validV2Time(stamp, now) {
		t.Fatalf("durable floor equality did not fail expiry closed: now=%v err=%v", now, err)
	}
	token := Session(enc64(make([]byte, 32)))
	ctx := context.Background()
	assertRejected := func(t *testing.T) {
		t.Helper()
		start := meCalls
		var f *Failure
		if _, err := auth.meGrants(ctx, token); !errors.As(err, &f) || f.Code != CodeProtocolViolation {
			t.Errorf("authentication /v2/me accepted unqualified expiry: %v", err)
		}
		if _, err := transport.AuthorizeTarget(ctx, token, Stable, ""); !errors.As(err, &f) || f.Code != CodeProtocolViolation {
			t.Errorf("selection /v2/me accepted unqualified expiry: %v", err)
		}
		if meCalls != start+2 || metadataCalls != 0 {
			t.Errorf("expected two /v2/me reads and no metadata, got %d and %d", meCalls-start, metadataCalls)
		}
	}
	t.Run("durable-floor-equality", assertRejected)
	t.Run("unreadable-state", func(t *testing.T) {
		me.ExpiresAt = expiry.Add(time.Minute).Format("2006-01-02T15:04:05Z")
		for _, reader := range []func(context.Context, Session) ([]Channel, error){func(ctx context.Context, token Session) ([]Channel, error) {
			return auth.meGrants(ctx, token)
		}, transport.currentEntitlements} {
			if grants, err := reader(ctx, token); err != nil || len(grants) != 1 || grants[0] != Stable {
				t.Fatalf("positive /v2/me control: %v %v", grants, err)
			}
		}
		if err := os.Rename(trust.Store.Path, trust.Store.Path+".saved"); err != nil {
			t.Fatal(err)
		}
		if err := os.Mkdir(trust.Store.Path, 0700); err != nil {
			t.Fatal(err)
		}
		assertRejected(t)
	})
	other, err := NewHTTPClient(HTTPConfig{Origin: "https://qa.example", RootCAs: x509.NewCertPool()})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := New(other, auth, trust); err == nil {
		t.Fatal("V2 bearer issuer and delivery transport were allowed to differ")
	}
}
