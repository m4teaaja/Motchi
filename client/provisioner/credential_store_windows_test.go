//go:build windows

package provisioner

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func TestDPAPIUserCredentialStoreProtectsDeviceKeyAndRotatingSession(t *testing.T) {
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatalf("test root could not be resolved: %v", err)
	}
	store, err := newUserCredentialStoreAt(filepath.Join(root, "auth"))
	if err != nil {
		t.Fatalf("protected test root could not be established: %v", err)
	}
	ctx := context.Background()
	keys := store.DeviceKeys()
	if _, err := keys.Load(ctx); !errors.Is(err, ErrDeviceKeyNotFound) {
		t.Fatalf("missing device identity was not reported: %v", err)
	}
	key, err := keys.Create(ctx)
	if err != nil {
		t.Fatalf("device identity creation failed: %v", err)
	}
	private := key.(*protectedDeviceKey).private
	public := key.PublicKey()
	message := []byte("owned QA device key proof")
	signature, err := key.Sign(message)
	if err != nil || !ed25519.Verify(public, message, signature) {
		t.Fatal("device key did not produce a valid signature")
	}
	protected, err := os.ReadFile(filepath.Join(store.root, deviceKeyFileName))
	if err != nil || bytes.Contains(protected, private) {
		t.Fatal("device private key was not protected at rest")
	}
	loaded, err := keys.Load(ctx)
	if err != nil || !bytes.Equal(loaded.PublicKey(), public) {
		t.Fatal("device key identity did not survive DPAPI reload")
	}

	sessions := store.RememberedSessions()
	first := make([]byte, 32)
	second := make([]byte, 32)
	if _, err := rand.Read(first); err != nil {
		t.Fatal(err)
	}
	if _, err := rand.Read(second); err != nil {
		t.Fatal(err)
	}
	if err := sessions.Store(ctx, first); err != nil {
		t.Fatalf("session storage failed: %v", err)
	}
	stored, err := sessions.Load(ctx)
	if err != nil || !bytes.Equal(stored, first) {
		t.Fatal("stored session did not round-trip")
	}
	if err := sessions.Rotate(ctx, second, first); err == nil {
		t.Fatal("rotation accepted a wrong predecessor")
	}
	stored, err = sessions.Load(ctx)
	if err != nil || !bytes.Equal(stored, first) {
		t.Fatal("failed rotation changed the predecessor")
	}
	if err := sessions.Rotate(ctx, first, second); err != nil {
		t.Fatalf("valid session rotation failed: %v", err)
	}
	stored, err = sessions.Load(ctx)
	if err != nil || !bytes.Equal(stored, second) {
		t.Fatal("rotated session did not round-trip")
	}
	if err := sessions.Clear(ctx); err != nil {
		t.Fatalf("session clear failed: %v", err)
	}
	if _, err := sessions.Load(ctx); err == nil {
		t.Fatal("cleared session remained available")
	}
	wipe(private)
	wipe(first)
	wipe(second)
	wipe(stored)
}
