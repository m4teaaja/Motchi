//go:build windows

package provisioner

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"path/filepath"
	"sync"
	"syscall"
	"unsafe"
)

const (
	credentialFileLimit = 16 << 10
	credentialDataLimit = 4 << 10
	protectUIForbidden  = 1
	moveReplaceExisting = 1
	moveWriteThrough    = 8
)

var (
	crypt32              = syscall.NewLazyDLL("crypt32.dll")
	cryptProtectData     = crypt32.NewProc("CryptProtectData")
	cryptUnprotectData   = crypt32.NewProc("CryptUnprotectData")
	coTaskMemFree        = syscall.NewLazyDLL("ole32.dll").NewProc("CoTaskMemFree")
	moveFileExW          = kernel.NewProc("MoveFileExW")
	deleteFileW          = kernel.NewProc("DeleteFileW")
	shGetKnownFolderPath = syscall.NewLazyDLL("shell32.dll").NewProc("SHGetKnownFolderPath")
	deviceKeyEntropy     = []byte("Motchi.Standalone.DeviceKey.v1")
	rememberedEntropy    = []byte("Motchi.Standalone.RememberedSession.v1")
	deviceKeyFileName    = "device-key.dpapi"
	rememberedFileName   = "remembered-session.dpapi"
)

type dataBlob struct {
	size uint32
	pad  uint32
	data *byte
}

type knownFolderID struct {
	data1 uint32
	data2 uint16
	data3 uint16
	data4 [8]byte
}

type UserCredentialStore struct {
	root string
	mu   sync.Mutex
}

type protectedDeviceKey struct{ private ed25519.PrivateKey }

func (k *protectedDeviceKey) PublicKey() ed25519.PublicKey {
	if k == nil || len(k.private) != ed25519.PrivateKeySize {
		return nil
	}
	return append(ed25519.PublicKey(nil), k.private[ed25519.SeedSize:]...)
}

func (k *protectedDeviceKey) Sign(message []byte) ([]byte, error) {
	if k == nil || len(k.private) != ed25519.PrivateKeySize || len(message) > credentialDataLimit {
		return nil, errors.New("device key unavailable")
	}
	return ed25519.Sign(k.private, message), nil
}

// NewUserCredentialStore uses one fixed user-scoped LocalAppData location.
// DPAPI remains user scoped (CRYPTPROTECT_LOCAL_MACHINE is never requested).
func NewUserCredentialStore() (*UserCredentialStore, error) {
	local, err := localAppDataPath()
	if err != nil {
		return nil, errors.New("user credential root unavailable")
	}
	root := filepath.Join(local, "MotchiStandaloneDev", "auth")
	store, err := newUserCredentialStoreAt(root)
	if err != nil {
		return nil, errors.New("user credential root is not protected")
	}
	return store, nil
}

func newUserCredentialStoreAt(root string) (*UserCredentialStore, error) {
	if !filepath.IsAbs(root) || filepath.VolumeName(root) == "" {
		return nil, errors.New("invalid credential root")
	}
	parent := filepath.Dir(root)
	if err := ensureProtectedDirectory(parent); err != nil {
		return nil, err
	}
	if err := ensureProtectedDirectory(root); err != nil {
		return nil, err
	}
	release, err := pinStageRoot(context.Background(), root)
	if err != nil {
		return nil, err
	}
	release()
	return &UserCredentialStore{root: filepath.Clean(root)}, nil
}

func ensureProtectedDirectory(path string) error {
	if err := makeStageDir(path); err == nil {
		return nil
	}
	release, err := pinStageDir(path)
	if err != nil {
		return err
	}
	release()
	return nil
}

func localAppDataPath() (string, error) {
	// FOLDERID_LocalAppData = F1B32785-6FBA-4FCF-9D55-7B8E7F157091.
	folder := knownFolderID{data1: 0xF1B32785, data2: 0x6FBA, data3: 0x4FCF,
		data4: [8]byte{0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}}
	var result *uint16
	status, _, _ := shGetKnownFolderPath.Call(uintptr(unsafe.Pointer(&folder)), 0x4000, 0,
		uintptr(unsafe.Pointer(&result)))
	if status != 0 || result == nil {
		return "", errors.New("LocalAppData unavailable")
	}
	defer coTaskMemFree.Call(uintptr(unsafe.Pointer(result)))
	path := syscall.UTF16ToString((*[32768]uint16)(unsafe.Pointer(result))[:])
	if path == "" || !filepath.IsAbs(path) || len(filepath.VolumeName(path)) != 2 {
		return "", errors.New("invalid LocalAppData")
	}
	return path, nil
}

func dpapi(input, entropy []byte, protect bool) ([]byte, error) {
	if len(input) == 0 || len(input) > credentialDataLimit || len(entropy) == 0 || len(entropy) > 128 {
		return nil, errors.New("invalid protected value")
	}
	in := dataBlob{size: uint32(len(input)), data: &input[0]}
	additional := dataBlob{size: uint32(len(entropy)), data: &entropy[0]}
	var out dataBlob
	var result uintptr
	if protect {
		result, _, _ = cryptProtectData.Call(uintptr(unsafe.Pointer(&in)), 0,
			uintptr(unsafe.Pointer(&additional)), 0, 0, protectUIForbidden, uintptr(unsafe.Pointer(&out)))
	} else {
		result, _, _ = cryptUnprotectData.Call(uintptr(unsafe.Pointer(&in)), 0,
			uintptr(unsafe.Pointer(&additional)), 0, 0, protectUIForbidden, uintptr(unsafe.Pointer(&out)))
	}
	if result == 0 || out.data == nil || out.size == 0 || out.size > credentialFileLimit {
		if out.data != nil {
			localFree.Call(uintptr(unsafe.Pointer(out.data)))
		}
		return nil, errors.New("credential protection failed")
	}
	defer localFree.Call(uintptr(unsafe.Pointer(out.data)))
	plain := unsafe.Slice(out.data, int(out.size))
	return append([]byte(nil), plain...), nil
}

func (s *UserCredentialStore) read(name string, entropy []byte) ([]byte, error) {
	if s == nil || (name != deviceKeyFileName && name != rememberedFileName) {
		return nil, errors.New("credential unavailable")
	}
	release, err := pinStageRoot(context.Background(), s.root)
	if err != nil {
		return nil, errors.New("credential root unavailable")
	}
	defer release()
	path := filepath.Join(s.root, name)
	wide, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return nil, errors.New("credential unavailable")
	}
	h, err := syscall.CreateFile(wide, syscall.GENERIC_READ, syscall.FILE_SHARE_READ, nil,
		syscall.OPEN_EXISTING, openReparsePoint|syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return nil, err
	}
	f := os.NewFile(uintptr(h), path)
	defer f.Close()
	var info syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(syscall.Handle(f.Fd()), &info); err != nil ||
		info.NumberOfLinks != 1 || info.FileAttributes&(reparsePoint|syscall.FILE_ATTRIBUTE_DIRECTORY) != 0 {
		return nil, errors.New("invalid credential file identity")
	}
	size := uint64(info.FileSizeHigh)<<32 | uint64(info.FileSizeLow)
	if size == 0 || size > credentialFileLimit {
		return nil, errors.New("invalid credential file size")
	}
	ciphertext := make([]byte, int(size))
	if _, err := io.ReadFull(f, ciphertext); err != nil {
		wipe(ciphertext)
		return nil, errors.New("credential read failed")
	}
	plain, err := dpapi(ciphertext, entropy, false)
	wipe(ciphertext)
	return plain, err
}

func (s *UserCredentialStore) write(name string, entropy, plaintext []byte, replace bool) error {
	if s == nil || (name != deviceKeyFileName && name != rememberedFileName) ||
		len(plaintext) == 0 || len(plaintext) > credentialDataLimit {
		return errors.New("invalid credential write")
	}
	release, err := pinStageRoot(context.Background(), s.root)
	if err != nil {
		return errors.New("credential root unavailable")
	}
	defer release()
	ciphertext, err := dpapi(plaintext, entropy, true)
	if err != nil {
		return err
	}
	defer wipe(ciphertext)
	var random [12]byte
	if _, err := rand.Read(random[:]); err != nil {
		return errors.New("credential write failed")
	}
	temp := filepath.Join(s.root, name+".tmp-"+fmtHex(random[:]))
	target := filepath.Join(s.root, name)
	wideTemp, err := syscall.UTF16PtrFromString(`\\?\` + temp)
	if err != nil {
		return errors.New("credential write failed")
	}
	h, err := syscall.CreateFile(wideTemp, syscall.GENERIC_WRITE, syscall.FILE_SHARE_READ, nil,
		syscall.CREATE_NEW, openReparsePoint|syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return errors.New("credential write failed")
	}
	tempFile := os.NewFile(uintptr(h), temp)
	cleanTemp := true
	defer func() {
		_ = tempFile.Close()
		if cleanTemp {
			_ = os.Remove(temp)
		}
	}()
	if err := checkStageFile(tempFile); err != nil {
		return errors.New("credential write failed")
	}
	if err := writeAll(tempFile, ciphertext); err != nil || tempFile.Sync() != nil {
		return errors.New("credential write failed")
	}
	if err := tempFile.Close(); err != nil {
		return errors.New("credential write failed")
	}
	wideTarget, err := syscall.UTF16PtrFromString(`\\?\` + target)
	if err != nil {
		return errors.New("credential write failed")
	}
	flags := uintptr(moveWriteThrough)
	if replace {
		flags |= moveReplaceExisting
	}
	if ok, _, _ := moveFileExW.Call(uintptr(unsafe.Pointer(wideTemp)), uintptr(unsafe.Pointer(wideTarget)), flags); ok == 0 {
		return errors.New("credential write failed")
	}
	cleanTemp = false
	return nil
}

func (s *UserCredentialStore) LoadDeviceKey(context.Context) (DeviceKey, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	private, err := s.read(deviceKeyFileName, deviceKeyEntropy)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) || errors.Is(err, syscall.ERROR_FILE_NOT_FOUND) {
			return nil, ErrDeviceKeyNotFound
		}
		return nil, errors.New("device key unavailable")
	}
	defer wipe(private)
	if len(private) != ed25519.PrivateKeySize {
		return nil, errors.New("device key unavailable")
	}
	owned := append(ed25519.PrivateKey(nil), private...)
	derived := ed25519.NewKeyFromSeed(owned[:ed25519.SeedSize])
	if subtle.ConstantTimeCompare(derived, owned) != 1 {
		wipe(derived)
		wipe(owned)
		return nil, errors.New("device key unavailable")
	}
	wipe(derived)
	return &protectedDeviceKey{private: owned}, nil
}

func (s *UserCredentialStore) CreateDeviceKey(context.Context) (DeviceKey, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	public, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return nil, errors.New("device key creation failed")
	}
	defer wipe(private)
	if subtle.ConstantTimeCompare(private[ed25519.SeedSize:], public) != 1 {
		return nil, errors.New("device key creation failed")
	}
	if err := s.write(deviceKeyFileName, deviceKeyEntropy, private, false); err != nil {
		return nil, errors.New("device key storage failed")
	}
	return &protectedDeviceKey{private: append(ed25519.PrivateKey(nil), private...)}, nil
}

func (s *UserCredentialStore) LoadSession(context.Context) ([]byte, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	token, err := s.read(rememberedFileName, rememberedEntropy)
	if err != nil {
		return nil, errors.New("remembered session unavailable")
	}
	if len(token) != 32 {
		wipe(token)
		return nil, errors.New("remembered session unavailable")
	}
	return token, nil
}

func (s *UserCredentialStore) StoreSession(_ context.Context, token []byte) error {
	if len(token) != 32 {
		return errors.New("invalid remembered session")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	current, err := s.read(rememberedFileName, rememberedEntropy)
	if err == nil {
		wipe(current)
		return errors.New("remembered session already exists")
	} else if !errors.Is(err, os.ErrNotExist) && !errors.Is(err, syscall.ERROR_FILE_NOT_FOUND) {
		return errors.New("remembered session unavailable")
	}
	return s.write(rememberedFileName, rememberedEntropy, token, false)
}

func (s *UserCredentialStore) RotateSession(_ context.Context, predecessor, successor []byte) error {
	if len(predecessor) != 32 || len(successor) != 32 {
		return errors.New("invalid remembered session")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	current, err := s.read(rememberedFileName, rememberedEntropy)
	if err != nil {
		return errors.New("remembered session unavailable")
	}
	defer wipe(current)
	if subtle.ConstantTimeCompare(current, predecessor) != 1 {
		return errors.New("remembered session changed")
	}
	return s.write(rememberedFileName, rememberedEntropy, successor, true)
}

func (s *UserCredentialStore) ClearSession(context.Context) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	path := filepath.Join(s.root, rememberedFileName)
	release, err := pinStageRoot(context.Background(), s.root)
	if err != nil {
		return errors.New("credential root unavailable")
	}
	defer release()
	wide, err := syscall.UTF16PtrFromString(`\\?\` + path)
	if err != nil {
		return errors.New("remembered session clear failed")
	}
	if ok, _, callErr := deleteFileW.Call(uintptr(unsafe.Pointer(wide))); ok == 0 &&
		!errors.Is(callErr, syscall.ERROR_FILE_NOT_FOUND) {
		return errors.New("remembered session clear failed")
	}
	return nil
}

func (s *UserCredentialStore) DeviceKeys() DeviceKeyStore { return deviceKeyStoreAdapter{store: s} }
func (s *UserCredentialStore) RememberedSessions() RememberedSessionStore {
	return rememberedSessionStoreAdapter{store: s}
}

type deviceKeyStoreAdapter struct{ store *UserCredentialStore }

func (a deviceKeyStoreAdapter) Load(ctx context.Context) (DeviceKey, error) {
	return a.store.LoadDeviceKey(ctx)
}
func (a deviceKeyStoreAdapter) Create(ctx context.Context) (DeviceKey, error) {
	return a.store.CreateDeviceKey(ctx)
}

type rememberedSessionStoreAdapter struct{ store *UserCredentialStore }

func (a rememberedSessionStoreAdapter) Load(ctx context.Context) ([]byte, error) {
	return a.store.LoadSession(ctx)
}
func (a rememberedSessionStoreAdapter) Store(ctx context.Context, value []byte) error {
	return a.store.StoreSession(ctx, value)
}
func (a rememberedSessionStoreAdapter) Rotate(ctx context.Context, old, next []byte) error {
	return a.store.RotateSession(ctx, old, next)
}
func (a rememberedSessionStoreAdapter) Clear(ctx context.Context) error {
	return a.store.ClearSession(ctx)
}

var _ DeviceKeyStore = deviceKeyStoreAdapter{}
var _ RememberedSessionStore = rememberedSessionStoreAdapter{}

func fmtHex(input []byte) string { return hex.EncodeToString(input) }

func writeAll(writer io.Writer, bytes []byte) error {
	for len(bytes) > 0 {
		count, err := writer.Write(bytes)
		if err != nil {
			return err
		}
		if count == 0 {
			return io.ErrShortWrite
		}
		bytes = bytes[count:]
	}
	return nil
}
