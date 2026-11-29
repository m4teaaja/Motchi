package service_test

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

type clock struct{ now time.Time }

func (c *clock) Now() time.Time { return c.now }

type repo struct {
	mu         sync.Mutex
	accounts   map[string]svc.Account
	devices    map[string]svc.Device
	challenges map[string]svc.Challenge
	sessions   map[string]svc.Session
	refresh    map[string]svc.Refresh
	audits     []string
	now        func() time.Time
}

func newRepo(c *clock) *repo {
	return &repo{accounts: map[string]svc.Account{}, devices: map[string]svc.Device{}, challenges: map[string]svc.Challenge{}, sessions: map[string]svc.Session{}, refresh: map[string]svc.Refresh{}, now: func() time.Time { return c.Now() }}
}
func (r *repo) CreateChallenge(_ context.Context, c svc.Challenge) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.challenges[c.ID] = c
	return nil
}
func (r *repo) ConsumeChallenge(_ context.Context, id string, now time.Time) (svc.Challenge, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	c, ok := r.challenges[id]
	delete(r.challenges, id)
	if !ok || !c.ExpiresAt.After(now) {
		return c, svc.ErrUnauth
	}
	return c, nil
}
func (r *repo) AccountByDiscord(_ context.Context, id string) (svc.Account, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	a, ok := r.accounts[id]
	if !ok {
		return a, svc.ErrNotFound
	}
	return a, nil
}
func (r *repo) CreateAccount(_ context.Context, id string) (svc.Account, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	a := svc.Account{ID: id, DiscordID: id, Epoch: 1}
	r.accounts[id] = a
	return a, nil
}
func (r *repo) DeviceByAccount(_ context.Context, id string) (svc.Device, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.devices[id]
	if !ok {
		return d, svc.ErrNotFound
	}
	return d, nil
}
func (r *repo) RegisterDevice(_ context.Context, d svc.Device) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if _, ok := r.devices[d.AccountID]; ok {
		return svc.ErrConflict
	}
	r.devices[d.AccountID] = d
	return nil
}
func (r *repo) Issue(_ context.Context, s svc.Session, ref *svc.Refresh, old []byte, cap int) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	a := r.accounts[s.AccountID]
	d := r.devices[s.AccountID]
	if a.Disabled || d.Revoked || a.Epoch != s.Epoch {
		return svc.ErrUnauth
	}
	count := 0
	for _, x := range r.sessions {
		if x.AccountID == s.AccountID && !x.Revoked && x.ExpiresAt.After(r.now()) {
			count++
		}
	}
	if count >= cap {
		return svc.ErrCapacity
	}
	if len(old) > 0 {
		x, ok := r.refresh[string(old)]
		if !ok || x.Revoked || !x.ExpiresAt.After(r.now()) || ref == nil || ref.Generation != x.Generation+1 {
			return svc.ErrUnauth
		}
		x.Revoked = true
		r.refresh[string(old)] = x
	}
	r.sessions[string(s.Digest)] = s
	if ref != nil {
		r.refresh[string(ref.Digest)] = *ref
	}
	return nil
}
func (r *repo) Session(_ context.Context, digest []byte) (svc.Session, svc.Account, svc.Device, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	s, ok := r.sessions[string(digest)]
	if !ok {
		return s, svc.Account{}, svc.Device{}, svc.ErrUnauth
	}
	return s, r.accounts[s.AccountID], r.devices[s.AccountID], nil
}
func (r *repo) RevokeSession(_ context.Context, d []byte) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	s, ok := r.sessions[string(d)]
	if !ok {
		return svc.ErrUnauth
	}
	s.Revoked = true
	r.sessions[string(d)] = s
	return nil
}
func (r *repo) Refresh(_ context.Context, d []byte) (svc.Refresh, svc.Account, svc.Device, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	x, ok := r.refresh[string(d)]
	if !ok {
		return x, svc.Account{}, svc.Device{}, svc.ErrUnauth
	}
	return x, r.accounts[x.AccountID], r.devices[x.AccountID], nil
}
func (r *repo) ListDevices(_ context.Context, id string) ([]svc.Device, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.devices[id]
	if !ok {
		return []svc.Device{}, nil
	}
	return []svc.Device{d}, nil
}
func (r *repo) ResetHWID(_ context.Context, id, actor, reason string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.devices[id]
	if !ok {
		return svc.ErrNotFound
	}
	d.HWIDSignal = ""
	d.HWIDResetPending = true
	r.devices[id] = d
	r.audits = append(r.audits, "hwid-reset:"+actor+":"+reason)
	return nil
}
func (r *repo) BindHWID(_ context.Context, id, signal string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.devices[id]
	if !ok || !d.HWIDResetPending || d.HWIDSignal != "" {
		return svc.ErrConflict
	}
	d.HWIDSignal = signal
	d.HWIDResetPending = false
	r.devices[id] = d
	r.audits = append(r.audits, "hwid-rebind:"+id)
	return nil
}
func (r *repo) RevokeDevice(_ context.Context, id, actor, reason string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	d, ok := r.devices[id]
	if !ok {
		return svc.ErrNotFound
	}
	d.Revoked = true
	r.devices[id] = d
	for k, x := range r.sessions {
		if x.AccountID == id {
			x.Revoked = true
			r.sessions[k] = x
		}
	}
	for k, x := range r.refresh {
		if x.AccountID == id {
			x.Revoked = true
			r.refresh[k] = x
		}
	}
	r.audits = append(r.audits, "device-revoke:"+actor+":"+reason)
	return nil
}
func (r *repo) DisableAccount(_ context.Context, id, actor, reason string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	a, ok := r.accounts[id]
	if !ok {
		return svc.ErrNotFound
	}
	a.Disabled = true
	a.Epoch++
	r.accounts[id] = a
	r.audits = append(r.audits, "account-disable:"+actor+":"+reason)
	return nil
}
func (r *repo) AuditEvent(_ context.Context, actor, action, outcome, details string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.audits = append(r.audits, actor+":"+action+":"+outcome+":"+details)
	return nil
}

type discord struct {
	mu      sync.Mutex
	roles   map[string][]string
	members map[string]bool
}

func (d *discord) ExchangeAuthorizationCode(_ context.Context, code, verifier string) (svc.DiscordIdentity, error) {
	if code != "valid-code" || len(verifier) < 43 {
		return svc.DiscordIdentity{}, svc.ErrUnauth
	}
	return svc.DiscordIdentity{UserID: "discord-user-1"}, nil
}
func (d *discord) Membership(_ context.Context, id string) (svc.DiscordMembership, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return svc.DiscordMembership{InGuild: d.members[id], RoleIDs: append([]string(nil), d.roles[id]...)}, nil
}

type inventory struct {
	opens         int
	metadataCalls int
	blob          svc.InventoryBlob
	channel       svc.Channel
}

func (i *inventory) Metadata(context.Context, string) (svc.InventoryBlob, error) {
	i.metadataCalls++
	return i.blob, nil
}
func (i *inventory) Target(context.Context, string) (svc.InventoryBlob, svc.Channel, error) {
	return i.blob, i.channel, nil
}
func (i *inventory) makeBlob(body string) {
	sum := sha256.Sum256([]byte(body))
	i.blob = svc.InventoryBlob{Size: int64(len(body)), SHA256: hex.EncodeToString(sum[:]), Open: func() (io.ReadCloser, error) { i.opens++; return io.NopCloser(strings.NewReader(body)), nil }}
}

type fixture struct {
	identity   *svc.IdentityService
	repository *repo
	provider   *discord
	private    ed25519.PrivateKey
	public     ed25519.PublicKey
	time       *clock
}

func setup(t *testing.T) fixture {
	t.Helper()
	now := &clock{now: time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)}
	r := newRepo(now)
	d := &discord{roles: map[string][]string{"discord-user-1": {"beta-role"}}, members: map[string]bool{"discord-user-1": true}}
	pub, priv, e := ed25519.GenerateKey(rand.Reader)
	if e != nil {
		t.Fatal(e)
	}
	identity := &svc.IdentityService{Repo: r, Discord: d, Config: svc.IdentityConfig{Clock: now, Roles: svc.RoleIDs{Customer: "customer-role", BetaTester: "beta-role", Developer: "developer-role", Admin: "admin-role"}, HWIDHMACKey: []byte(strings.Repeat("test-only-hwid-key-", 2)), Admission: svc.NewAdmission(svc.AdmissionConfig{Window: time.Minute, PerAlias: 20, PerAccount: 20, PerSource: 40, Shared: 100, MaxBuckets: 100}, now)}}
	return fixture{identity, r, d, priv, pub, now}
}
func (f fixture) login(t *testing.T, remember bool) svc.AuthResult {
	return f.loginWithSignal(t, remember, "")
}
func (f fixture) loginWithSignal(t *testing.T, remember bool, hwid string) svc.AuthResult {
	t.Helper()
	c, e := f.identity.IssueChallenge(context.Background())
	if e != nil {
		t.Fatal(e)
	}
	proof := ed25519.Sign(f.private, c.Nonce)
	out, e := f.identity.Login(context.Background(), svc.LoginRequest{Code: "valid-code", Verifier: strings.Repeat("v", 43), ChallengeID: c.ID, State: c.State, PublicKey: base64.RawURLEncoding.EncodeToString(f.public), Proof: base64.RawURLEncoding.EncodeToString(proof), HWIDSignal: hwid, Remember: remember, Source: "203.0.113.9"})
	if e != nil {
		t.Fatal(e)
	}
	return out
}

func TestRoleHierarchyDeviceBindingAndLiveEntitlementRevocation(t *testing.T) {
	f := setup(t)
	customer := f.identity.Config.Roles.Channels([]string{"customer-role"})
	beta := f.identity.Config.Roles.Channels([]string{"beta-role"})
	dev := f.identity.Config.Roles.Channels([]string{"developer-role"})
	admin := f.identity.Config.Roles.Channels([]string{"admin-role"})
	if strings.Join(channels(customer), ",") != "stable" || strings.Join(channels(beta), ",") != "stable,beta" || strings.Join(channels(dev), ",") != "stable,beta,dev" || strings.Join(channels(admin), ",") != "stable,beta,dev" {
		t.Fatalf("role mapping customer=%v beta=%v dev=%v admin=%v", customer, beta, dev, admin)
	}
	out := f.login(t, true)
	if len(out.RefreshToken) != 43 || len(out.AccessToken) != 43 || strings.Join(channels(out.Entitlements), ",") != "stable,beta" {
		t.Fatalf("session result %#v", out)
	}
	if _, _, _, e := f.identity.Authorize(context.Background(), out.AccessToken, nil); e != nil {
		t.Fatal(e)
	}
	f.provider.mu.Lock()
	f.provider.roles["discord-user-1"] = []string{"customer-role"}
	f.provider.mu.Unlock()
	betaChannel := svc.Beta
	if _, _, _, e := f.identity.Authorize(context.Background(), out.AccessToken, &betaChannel); e != svc.ErrForbidden {
		t.Fatalf("revoked role authorization=%v", e)
	}
	otherPub, otherPriv, _ := ed25519.GenerateKey(rand.Reader)
	c, _ := f.identity.IssueChallenge(context.Background())
	proof := ed25519.Sign(otherPriv, c.Nonce)
	_, err := f.identity.Login(context.Background(), svc.LoginRequest{Code: "valid-code", Verifier: strings.Repeat("v", 43), ChallengeID: c.ID, State: c.State, PublicKey: base64.RawURLEncoding.EncodeToString(otherPub), Proof: base64.RawURLEncoding.EncodeToString(proof), Source: "203.0.113.10"})
	if err != svc.ErrForbidden {
		t.Fatalf("second device registration=%v", err)
	}
}
func channels(c []svc.Channel) []string {
	out := make([]string, len(c))
	for i, v := range c {
		out[i] = string(v)
	}
	return out
}

func TestRememberRefreshRotatesAndChecksDeviceProofAndRoles(t *testing.T) {
	f := setup(t)
	out := f.login(t, true)
	c, _ := f.identity.IssueChallenge(context.Background())
	bad := make([]byte, ed25519.SignatureSize)
	if _, e := f.identity.RefreshSession(context.Background(), out.RefreshToken, c.ID, c.State, base64.RawURLEncoding.EncodeToString(bad)); e == nil {
		t.Fatal("invalid device proof refreshed session")
	}
	c, e := f.identity.IssueChallenge(context.Background())
	if e != nil {
		t.Fatal(e)
	}
	proof := ed25519.Sign(f.private, c.Nonce)
	next, e := f.identity.RefreshSession(context.Background(), out.RefreshToken, c.ID, c.State, base64.RawURLEncoding.EncodeToString(proof))
	if e != nil {
		t.Fatal(e)
	}
	if next.RefreshToken == out.RefreshToken || len(next.RefreshToken) != 43 {
		t.Fatal("refresh token was not rotated")
	}
	if _, e = f.identity.RefreshSession(context.Background(), out.RefreshToken, c.ID, c.State, base64.RawURLEncoding.EncodeToString(proof)); e == nil {
		t.Fatal("rotated refresh token replay accepted")
	}
	f.provider.mu.Lock()
	f.provider.members["discord-user-1"] = false
	f.provider.mu.Unlock()
	c, _ = f.identity.IssueChallenge(context.Background())
	proof = ed25519.Sign(f.private, c.Nonce)
	if _, e = f.identity.RefreshSession(context.Background(), next.RefreshToken, c.ID, c.State, base64.RawURLEncoding.EncodeToString(proof)); e != svc.ErrForbidden {
		t.Fatalf("removed guild member refresh=%v", e)
	}
}

func TestAccessAndRememberCredentialsExpireOnMockClock(t *testing.T) {
	f := setup(t)
	out := f.login(t, true)
	f.time.now = f.time.now.Add(5 * time.Minute)
	if _, _, _, err := f.identity.Authorize(context.Background(), out.AccessToken, nil); err != svc.ErrUnauth {
		t.Fatalf("expired access credential authorization=%v", err)
	}
	f.time.now = f.time.now.Add(30 * 24 * time.Hour)
	c, err := f.identity.IssueChallenge(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	proof := ed25519.Sign(f.private, c.Nonce)
	if _, err = f.identity.RefreshSession(context.Background(), out.RefreshToken, c.ID, c.State, base64.RawURLEncoding.EncodeToString(proof)); err != svc.ErrUnauth {
		t.Fatalf("expired refresh credential result=%v", err)
	}
}

func TestHWIDSignalCannotBeReboundWithoutAdminReset(t *testing.T) {
	f := setup(t)
	f.loginWithSignal(t, false, "bound-signal")
	c, err := f.identity.IssueChallenge(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	proof := ed25519.Sign(f.private, c.Nonce)
	_, err = f.identity.Login(context.Background(), svc.LoginRequest{Code: "valid-code", Verifier: strings.Repeat("v", 43), ChallengeID: c.ID, State: c.State, PublicKey: base64.RawURLEncoding.EncodeToString(f.public), Proof: base64.RawURLEncoding.EncodeToString(proof), HWIDSignal: "attacker-selected-signal"})
	if err != svc.ErrForbidden {
		t.Fatalf("unauthorized HWID rebind=%v", err)
	}
}

func TestDeniedTargetReturnsNoArtifactBytesAfterRoleWithdrawal(t *testing.T) {
	f := setup(t)
	out := f.login(t, false)
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("fixture executable")
	server := (&svc.Server{Identity: f.identity, Repo: f.repository, Inventory: inv}).Handler()
	ts := httptest.NewServer(server)
	defer ts.Close()
	target := inv.blob.SHA256 + ".motchi.exe"
	request, _ := http.NewRequest(http.MethodGet, ts.URL+"/v1/releases/targets/"+target, nil)
	request.Header.Set("Authorization", "Bearer "+out.AccessToken)
	f.provider.mu.Lock()
	f.provider.roles["discord-user-1"] = []string{"customer-role"}
	f.provider.mu.Unlock()
	response, e := http.DefaultClient.Do(request)
	if e != nil {
		t.Fatal(e)
	}
	body, _ := io.ReadAll(response.Body)
	response.Body.Close()
	if response.StatusCode != 403 || inv.opens != 0 || len(body) == 0 {
		t.Fatalf("denied response status=%d opens=%d body=%d", response.StatusCode, inv.opens, len(body))
	}
	if response.Header.Get("Cache-Control") != "no-store" {
		t.Fatal("artifact denial lacked no-store")
	}
	metadata, _ := http.NewRequest(http.MethodGet, ts.URL+"/v1/releases/metadata/1.beta.json", nil)
	metadata.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, e = http.DefaultClient.Do(metadata)
	if e != nil {
		t.Fatal(e)
	}
	response.Body.Close()
	if response.StatusCode != http.StatusForbidden || inv.metadataCalls != 0 {
		t.Fatalf("withdrawn beta metadata status=%d reads=%d", response.StatusCode, inv.metadataCalls)
	}
	startup, _ := http.NewRequest(http.MethodGet, ts.URL+"/v2/startup/check/beta", nil)
	startup.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, e = http.DefaultClient.Do(startup)
	if e != nil {
		t.Fatal(e)
	}
	response.Body.Close()
	if response.StatusCode != http.StatusForbidden {
		t.Fatalf("startup check after role withdrawal status=%d", response.StatusCode)
	}
	startup, _ = http.NewRequest(http.MethodGet, ts.URL+"/v2/startup/check/stable", nil)
	startup.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, e = http.DefaultClient.Do(startup)
	if e != nil {
		t.Fatal(e)
	}
	response.Body.Close()
	if response.StatusCode != http.StatusOK {
		t.Fatalf("still-entitled stable startup check status=%d", response.StatusCode)
	}
}

func TestProtectedReleaseStreamsVerifiedBytesWithoutCaching(t *testing.T) {
	f := setup(t)
	out := f.login(t, false)
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("signed fixture")
	server := httptest.NewServer((&svc.Server{Identity: f.identity, Repo: f.repository, Inventory: inv}).Handler())
	defer server.Close()
	req, _ := http.NewRequest(http.MethodGet, server.URL+"/v1/releases/targets/"+inv.blob.SHA256+".motchi.exe", nil)
	req.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	body, _ := io.ReadAll(response.Body)
	response.Body.Close()
	if response.StatusCode != http.StatusOK || string(body) != "signed fixture" {
		t.Fatalf("status=%d body=%q", response.StatusCode, body)
	}
	if response.Header.Get("Cache-Control") != "no-store" {
		t.Fatal("artifact response has cacheable semantics")
	}

	corrupt := &inventory{channel: svc.Beta}
	corrupt.makeBlob("signed fixture")
	corrupt.blob.Open = func() (io.ReadCloser, error) { return io.NopCloser(strings.NewReader("corrupt fixture")), nil }
	corruptServer := httptest.NewServer((&svc.Server{Identity: f.identity, Repo: f.repository, Inventory: corrupt}).Handler())
	defer corruptServer.Close()
	req, _ = http.NewRequest(http.MethodGet, corruptServer.URL+"/v1/releases/targets/"+corrupt.blob.SHA256+".motchi.exe", nil)
	req.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, err = http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	body, _ = io.ReadAll(response.Body)
	response.Body.Close()
	if response.StatusCode != http.StatusServiceUnavailable || strings.Contains(string(body), "corrupt fixture") {
		t.Fatalf("corrupt response status=%d body=%q", response.StatusCode, body)
	}
}

func TestEntitlementWithdrawalDuringSpoolStopsBeforeResponseStart(t *testing.T) {
	f := setup(t)
	out := f.login(t, false)
	inv := &inventory{channel: svc.Beta}
	inv.makeBlob("must not be delivered")
	inv.blob.Open = func() (io.ReadCloser, error) {
		inv.opens++
		f.provider.mu.Lock()
		f.provider.roles["discord-user-1"] = []string{"customer-role"}
		f.provider.mu.Unlock()
		return io.NopCloser(strings.NewReader("must not be delivered")), nil
	}
	server := httptest.NewServer((&svc.Server{Identity: f.identity, Repo: f.repository, Inventory: inv}).Handler())
	defer server.Close()
	req, _ := http.NewRequest(http.MethodGet, server.URL+"/v1/releases/targets/"+inv.blob.SHA256+".motchi.exe", nil)
	req.Header.Set("Authorization", "Bearer "+out.AccessToken)
	response, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	body, _ := io.ReadAll(response.Body)
	response.Body.Close()
	if response.StatusCode != http.StatusForbidden || strings.Contains(string(body), "must not be delivered") {
		t.Fatalf("mid-spool role withdrawal status=%d body=%q", response.StatusCode, body)
	}
}

func TestDiscordOAuthChallengeAndHTTPLoginNoPasswordRoute(t *testing.T) {
	f := setup(t)
	server := httptest.NewServer((&svc.Server{Identity: f.identity, Repo: f.repository}).Handler())
	defer server.Close()
	response, e := http.Post(server.URL+"/v1/sessions", "application/json", strings.NewReader(`{"username":"legacy","password":"must not exist"}`))
	if e != nil {
		t.Fatal(e)
	}
	response.Body.Close()
	if response.StatusCode != 404 {
		t.Fatalf("legacy password endpoint status=%d", response.StatusCode)
	}
	response, e = http.Post(server.URL+"/v2/device/challenges", "application/json", strings.NewReader(""))
	if e != nil {
		t.Fatal(e)
	}
	defer response.Body.Close()
	if response.StatusCode != 201 {
		t.Fatalf("challenge status=%d", response.StatusCode)
	}
	response, e = http.Post(server.URL+"/v2/sessions/discord", "application/json", strings.NewReader(`{"authorizationCode":"one","authorizationCode":"two"}`))
	if e != nil {
		t.Fatal(e)
	}
	response.Body.Close()
	if response.StatusCode != http.StatusBadRequest {
		t.Fatalf("duplicate JSON field status=%d", response.StatusCode)
	}
}

func TestAdminOnlyHWIDResetAndDeviceRevocation(t *testing.T) {
	f := setup(t)
	user := f.login(t, false)
	adminAccount := svc.Account{ID: "admin-user", DiscordID: "admin-user", Epoch: 1}
	f.repository.accounts[adminAccount.ID] = adminAccount
	f.provider.mu.Lock()
	f.provider.members[adminAccount.DiscordID] = true
	f.provider.roles[adminAccount.DiscordID] = []string{"admin-role"}
	f.provider.mu.Unlock()
	adminPub, _, _ := ed25519.GenerateKey(rand.Reader)
	adminHash := sha256.Sum256(adminPub)
	adminDevice := svc.Device{ID: hex.EncodeToString(adminHash[:16]), AccountID: adminAccount.ID, PublicKey: adminPub, RegisteredAt: f.time.Now()}
	if err := f.repository.RegisterDevice(context.Background(), adminDevice); err != nil {
		t.Fatal(err)
	}
	adminRaw := make([]byte, 32)
	if _, err := rand.Read(adminRaw); err != nil {
		t.Fatal(err)
	}
	adminDigest := sha256.Sum256(adminRaw)
	if err := f.repository.Issue(context.Background(), svc.Session{Digest: adminDigest[:], AccountID: adminAccount.ID, DeviceID: adminDevice.ID, Epoch: 1, ExpiresAt: f.time.Now().Add(time.Minute)}, nil, nil, 3); err != nil {
		t.Fatal(err)
	}
	adminToken := base64.RawURLEncoding.EncodeToString(adminRaw)
	f.repository.mu.Lock()
	device := f.repository.devices[user.Account]
	device.HWIDSignal = "fingerprint-hash"
	f.repository.devices[user.Account] = device
	f.repository.mu.Unlock()
	admins := &svc.AdminService{Identity: f.identity, Repo: f.repository}
	if err := admins.ResetDeviceHWID(context.Background(), user.AccessToken, user.Account, "approved owner request"); err != svc.ErrForbidden {
		t.Fatalf("non-admin HWID reset=%v", err)
	}
	devices, err := admins.List(context.Background(), adminToken, user.Account)
	if err != nil || len(devices) != 1 || !devices[0].HWIDRegistered {
		t.Fatalf("admin list %#v err=%v", devices, err)
	}
	if err = admins.ResetDeviceHWID(context.Background(), adminToken, user.Account, "approved owner request"); err != nil {
		t.Fatal(err)
	}
	devices, err = admins.List(context.Background(), adminToken, user.Account)
	if err != nil || devices[0].HWIDRegistered {
		t.Fatalf("post-reset devices %#v err=%v", devices, err)
	}
	// Reissue a properly proven login; only the admin reset made this rebind eligible.
	f.loginWithSignal(t, false, "rebound-signal")
	devices, err = admins.List(context.Background(), adminToken, user.Account)
	if err != nil || len(devices) != 1 || !devices[0].HWIDRegistered {
		t.Fatalf("post-rebind devices %#v err=%v", devices, err)
	}
	if err = admins.RevokeAccountDevice(context.Background(), adminToken, user.Account, "owner revoked device"); err != nil {
		t.Fatal(err)
	}
	if _, _, _, err = f.identity.Authorize(context.Background(), user.AccessToken, nil); err != svc.ErrUnauth {
		t.Fatalf("revoked device authorization=%v", err)
	}
	if err = admins.DisableAccount(context.Background(), adminToken, user.Account, "owner disabled account"); err != nil {
		t.Fatal(err)
	}
	if _, _, _, err = f.identity.Authorize(context.Background(), user.AccessToken, nil); err != svc.ErrUnauth {
		t.Fatalf("disabled account authorization=%v", err)
	}
}
