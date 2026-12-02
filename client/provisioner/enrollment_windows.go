//go:build windows

package provisioner

import (
	"context"
	"crypto/sha256"
	"crypto/x509"
	"encoding/hex"
	"errors"
	"io"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"golang.org/x/sys/windows/registry"
)

const (
	enrollmentSchema       = 1
	enrollmentBytesLimit   = 16 << 10
	enrollmentRootLimit    = policy.MaxRootBytes
	enrollmentCABundleMax  = 64 << 10
	enrollmentManifestName = "enrollment-v1.json"
	enrollmentRootName     = "root.json"
	enrollmentCAName       = "service-ca.pem"
)

// Set at link time by the enrolled QA build. An empty value deliberately
// disables network authentication; the manifest is never trusted by self-claim.
var enrollmentManifestSHA256 string

type enrollmentManifest struct {
	Schema             int    `json:"schema"`
	Environment        string `json:"environment"`
	Origin             string `json:"origin"`
	Issuer             string `json:"issuer"`
	Audience           string `json:"audience"`
	DiscordClientID    string `json:"discordClientId"`
	RedirectURI        string `json:"redirectUri"`
	RootVersion        int64  `json:"rootVersion"`
	RootSHA256         string `json:"rootSha256"`
	CASHA256           string `json:"caSha256"`
	ClockEarliest      string `json:"clockEarliest"`
	ClockLatest        string `json:"clockLatest"`
	MaxClockRegression uint64 `json:"maxClockRegressionMs"`
}

type ownedEnrollment struct {
	manifest    enrollmentManifest
	origin      *url.URL
	root        []byte
	caRoots     *x509.CertPool
	clock       policy.Store
	stage       string
	coordinator *Coordinator
}

func loadOwnedEnrollment() (*ownedEnrollment, error) {
	if len(enrollmentManifestSHA256) != 64 || strings.ToLower(enrollmentManifestSHA256) != enrollmentManifestSHA256 {
		return nil, errors.New("enrollment is not independently pinned")
	}
	if _, err := hex.DecodeString(enrollmentManifestSHA256); err != nil {
		return nil, errors.New("enrollment is not independently pinned")
	}
	base, err := localAppDataPath()
	if err != nil {
		return nil, errors.New("enrollment root unavailable")
	}
	rootDir := filepath.Join(base, "MotchiStandaloneDev", "enrollment-v1")
	if err := ensureProtectedDirectory(filepath.Dir(rootDir)); err != nil {
		return nil, errors.New("enrollment parent is not protected")
	}
	if err := ensureProtectedDirectory(rootDir); err != nil {
		return nil, errors.New("enrollment root is not protected")
	}
	manifestBytes, err := readProtectedEnrollmentFile(rootDir, enrollmentManifestName, enrollmentBytesLimit)
	if err != nil {
		return nil, errors.New("enrollment manifest unavailable")
	}
	defer wipe(manifestBytes)
	if policy.Digest(manifestBytes) != enrollmentManifestSHA256 {
		return nil, errors.New("enrollment manifest identity mismatch")
	}
	var manifest enrollmentManifest
	if err := decodeStrict(manifestBytes, &manifest); err != nil || !validEnrollmentManifest(manifest) {
		return nil, errors.New("enrollment manifest invalid")
	}
	root, err := readProtectedEnrollmentFile(rootDir, enrollmentRootName, enrollmentRootLimit)
	if err != nil || policy.Digest(root) != manifest.RootSHA256 {
		wipe(root)
		return nil, errors.New("enrolled release root invalid")
	}
	caBytes, err := readProtectedEnrollmentFile(rootDir, enrollmentCAName, enrollmentCABundleMax)
	if err != nil || policy.Digest(caBytes) != manifest.CASHA256 {
		wipe(root)
		wipe(caBytes)
		return nil, errors.New("enrolled service CA invalid")
	}
	caRoots := x509.NewCertPool()
	if !caRoots.AppendCertsFromPEM(caBytes) {
		wipe(root)
		wipe(caBytes)
		return nil, errors.New("enrolled service CA invalid")
	}
	wipe(caBytes)
	localRoot, err := localAppDataPath()
	if err != nil {
		wipe(root)
		return nil, errors.New("protected storage unavailable")
	}
	stateDir := filepath.Join(localRoot, "MotchiStandaloneDev", "trust")
	stageDir := filepath.Join(localRoot, "MotchiStandaloneDev", "staging")
	if ensureProtectedDirectory(filepath.Dir(stateDir)) != nil || ensureProtectedDirectory(stateDir) != nil ||
		ensureProtectedDirectory(stageDir) != nil {
		wipe(root)
		return nil, errors.New("protected storage unavailable")
	}
	clockEarliest, _ := time.Parse(time.RFC3339, manifest.ClockEarliest)
	clockLatest, _ := time.Parse(time.RFC3339, manifest.ClockLatest)
	clockPolicy := policy.ClockPolicy{Earliest: clockEarliest, Latest: clockLatest,
		MaxRegression: time.Duration(manifest.MaxClockRegression) * time.Millisecond}
	if !clockPolicy.Valid() {
		wipe(root)
		return nil, errors.New("enrolled clock policy invalid")
	}
	store := policy.Store{Path: filepath.Join(stateDir, "release-state.json"), Clock: policy.SystemClock{},
		ClockPolicy: clockPolicy, Timeout: 2 * time.Second}
	rootIdentity := policy.MetadataIdentity{Version: manifest.RootVersion, Length: int64(len(root)), SHA256: manifest.RootSHA256}
	if err := initializeEnrolledRoot(store, rootIdentity); err != nil {
		wipe(root)
		return nil, errors.New("enrolled release state unavailable")
	}
	transport, err := NewHTTPClient(HTTPConfig{Origin: manifest.Origin, RootCAs: caRoots, TrustedNow: store.Clock.Now})
	if err != nil {
		wipe(root)
		return nil, errors.New("enrolled service transport invalid")
	}
	credentials, err := NewUserCredentialStore()
	if err != nil {
		wipe(root)
		return nil, errors.New("protected credentials unavailable")
	}
	auth, err := NewHTTPV2Authenticator(HTTPV2AuthConfig{HTTP: transport, Issuer: manifest.Issuer,
		Audience: manifest.Audience, DiscordClientID: manifest.DiscordClientID, RedirectURI: manifest.RedirectURI,
		KeyStore: credentials.DeviceKeys(), Remembered: credentials.RememberedSessions(),
		Presenter: &ownedSignInPresenter{origin: transport.origin}, HWID: enrolledHWIDSignal})
	if err != nil {
		wipe(root)
		return nil, errors.New("enrolled authenticator invalid")
	}
	trust := ShellTrust{StagingRoot: stageDir, Root: rootIdentity, RootBytes: root,
		Host: policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: currentWindowsBuild(),
			ABIMajor: 1, ABIMinor: 0}, Store: store}
	coordinator, err := New(transport, auth, trust)
	if err != nil {
		wipe(root)
		return nil, errors.New("enrolled coordinator invalid")
	}
	origin, _ := url.Parse(manifest.Origin)
	return &ownedEnrollment{manifest: manifest, origin: origin, root: root, caRoots: caRoots,
		clock: store, stage: stageDir, coordinator: coordinator}, nil
}

func validEnrollmentManifest(m enrollmentManifest) bool {
	if m.Schema != enrollmentSchema || m.Environment != string(policy.Test) || !validDigest(m.RootSHA256) ||
		!validDigest(m.CASHA256) || m.RootVersion < 1 || m.MaxClockRegression > uint64((24*time.Hour)/time.Millisecond) {
		return false
	}
	u, err := url.Parse(m.Origin)
	if err != nil || u.Scheme != "https" || u.Hostname() == "" || u.User != nil || u.RawQuery != "" ||
		u.ForceQuery || u.Fragment != "" || u.Path != "" && u.Path != "/" || u.RawPath != "" {
		return false
	}
	return validV2Enrollment(m.Issuer) && validV2Enrollment(m.Audience) &&
		validDiscordAccount(m.DiscordClientID) && validRedirect(m.RedirectURI)
}

func validDigest(value string) bool {
	if len(value) != 64 || strings.ToLower(value) != value {
		return false
	}
	_, err := hex.DecodeString(value)
	return err == nil
}

func initializeEnrolledRoot(store policy.Store, root policy.MetadataIdentity) error {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	state, err := store.Snapshot(ctx)
	if err == nil {
		if state.Environment != policy.Test || state.Root != root {
			return policy.ErrRollback
		}
		return nil
	}
	if !errors.Is(err, policy.ErrStateMissing) {
		return err
	}
	return store.Enroll(ctx, policy.Test, root)
}

func readProtectedEnrollmentFile(root, name string, maxBytes int) ([]byte, error) {
	if name != enrollmentManifestName && name != enrollmentRootName && name != enrollmentCAName || maxBytes < 1 {
		return nil, errors.New("invalid enrollment file")
	}
	release, err := pinStageRoot(context.Background(), root)
	if err != nil {
		return nil, errors.New("enrollment root unavailable")
	}
	defer release()
	path := filepath.Join(root, name)
	wide, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return nil, errors.New("enrollment file unavailable")
	}
	h, err := syscall.CreateFile(wide, syscall.GENERIC_READ, syscall.FILE_SHARE_READ,
		nil, syscall.OPEN_EXISTING, openReparsePoint|syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return nil, errors.New("enrollment file unavailable")
	}
	file := os.NewFile(uintptr(h), path)
	defer file.Close()
	var info syscall.ByHandleFileInformation
	if syscall.GetFileInformationByHandle(syscall.Handle(file.Fd()), &info) != nil || info.NumberOfLinks != 1 ||
		info.FileAttributes&(reparsePoint|syscall.FILE_ATTRIBUTE_DIRECTORY) != 0 {
		return nil, errors.New("invalid enrollment file identity")
	}
	size := uint64(info.FileSizeHigh)<<32 | uint64(info.FileSizeLow)
	if size == 0 || size > uint64(maxBytes) {
		return nil, errors.New("invalid enrollment file size")
	}
	data := make([]byte, int(size))
	if _, err := io.ReadFull(file, data); err != nil {
		wipe(data)
		return nil, errors.New("enrollment file read failed")
	}
	return data, nil
}

func enrolledHWIDSignal(context.Context) ([]byte, error) {
	key, err := registry.OpenKey(registry.LOCAL_MACHINE, `SOFTWARE\Microsoft\Cryptography`, registry.QUERY_VALUE|registry.WOW64_64KEY)
	if err != nil {
		return nil, errors.New("device signal unavailable")
	}
	defer key.Close()
	guid, _, err := key.GetStringValue("MachineGuid")
	if err != nil || len(guid) < 16 || len(guid) > 128 {
		return nil, errors.New("device signal unavailable")
	}
	for _, r := range guid {
		if !(r >= '0' && r <= '9' || r >= 'a' && r <= 'f' || r >= 'A' && r <= 'F' || r == '-') {
			return nil, errors.New("device signal unavailable")
		}
	}
	sum := sha256.Sum256([]byte("Motchi.Standalone.HWID.v1:" + guid))
	return append([]byte(nil), sum[:]...), nil
}

func currentWindowsBuild() int {
	// RtlGetVersion avoids application-manifest compatibility shims.
	var version struct {
		Size, Major, Minor, Build, Platform uint32
		CSDVersion                          [128]uint16
	}
	version.Size = uint32(unsafe.Sizeof(version))
	proc := syscall.NewLazyDLL("ntdll.dll").NewProc("RtlGetVersion")
	if status, _, _ := proc.Call(uintptr(unsafe.Pointer(&version))); int32(status) != 0 || version.Build > 1<<31-1 {
		return 0
	}
	return int(version.Build)
}

func openAuthorizationBrowser(origin *url.URL, authorizationURL string) error {
	u, err := url.Parse(authorizationURL)
	if err != nil || origin == nil || u.Scheme != origin.Scheme || !strings.EqualFold(u.Host, origin.Host) ||
		u.Path != "/v2/sessions/discord/start" || u.RawQuery != "" || u.Fragment != "" {
		return errors.New("authorization URL refused")
	}
	operation, _ := syscall.UTF16PtrFromString("open")
	address, _ := syscall.UTF16PtrFromString(authorizationURL)
	shell := syscall.NewLazyDLL("shell32.dll").NewProc("ShellExecuteW")
	result, _, _ := shell.Call(0, uintptr(unsafe.Pointer(operation)), uintptr(unsafe.Pointer(address)), 0, 0, 1)
	if result <= 32 {
		return errors.New("authorization browser unavailable")
	}
	return nil
}
