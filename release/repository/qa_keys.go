package repository

import (
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"time"

	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

// QABundle is generated only for disposable local/test repositories. Private
// key encodings are returned to the caller so they can be stored outside the
// repository under the operator's local controls. The bundle is never added to
// the repository export.
type QABundle struct {
	Root       []byte
	Keys       KeySet
	Threshold  map[string]int
	PrivatePEM map[string][]byte
}

// NewQABundle creates a disposable Ed25519 root with 2-of-3 root and top-level
// targets keys, single-key timestamp/snapshot roles, and distinct delegated
// channel keys. It must not be used to establish production trust.
func NewQABundle(now, rootExpiry time.Time) (*QABundle, error) {
	now = now.UTC().Truncate(time.Second)
	rootExpiry = rootExpiry.UTC().Truncate(time.Second)
	if now.IsZero() || !rootExpiry.After(now) {
		return nil, ErrInvalid
	}
	root := metadata.Root(rootExpiry)
	root.Signed.Version = 1
	bundle := &QABundle{Keys: make(KeySet), Threshold: map[string]int{"stable": 1, "beta": 1, "dev": 1}, PrivatePEM: make(map[string][]byte)}
	for _, role := range []string{metadata.ROOT, metadata.TIMESTAMP, metadata.SNAPSHOT, metadata.TARGETS, "stable", "beta", "dev"} {
		count := 1
		if role == metadata.ROOT || role == metadata.TARGETS {
			count = 3
		}
		for i := 1; i <= count; i++ {
			pub, priv, err := ed25519.GenerateKey(rand.Reader)
			if err != nil {
				return nil, err
			}
			key, err := metadata.KeyFromPublicKey(pub)
			if err != nil {
				return nil, err
			}
			signer, err := signature.LoadSigner(priv, crypto.Hash(0))
			if err != nil {
				return nil, err
			}
			name := fmt.Sprintf("%s-%d.pem", role, i)
			der, err := x509.MarshalPKCS8PrivateKey(priv)
			if err != nil {
				return nil, err
			}
			bundle.PrivatePEM[name] = pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: der})
			if role == metadata.ROOT || role == metadata.TIMESTAMP || role == metadata.SNAPSHOT || role == metadata.TARGETS {
				if err := root.Signed.AddKey(key, role); err != nil {
					return nil, err
				}
			}
			bundle.Keys[role] = append(bundle.Keys[role], signer)
		}
		if role == metadata.ROOT || role == metadata.TARGETS {
			root.Signed.Roles[role].Threshold = 2
		}
	}
	if err := signRole(root, bundle.Keys[metadata.ROOT][:2], 2); err != nil {
		return nil, err
	}
	raw, err := root.ToBytes(false)
	if err != nil {
		return nil, err
	}
	bundle.Root = raw
	return bundle, nil
}

// LoadEd25519Signer loads a PKCS#8 Ed25519 private key for an explicitly
// selected role. It rejects non-Ed25519 keys and does not print key contents.
func LoadEd25519Signer(raw []byte) (signature.Signer, error) {
	block, _ := pem.Decode(raw)
	if block == nil || block.Type != "PRIVATE KEY" {
		return nil, ErrSigner
	}
	parsed, err := x509.ParsePKCS8PrivateKey(block.Bytes)
	if err != nil {
		return nil, ErrSigner
	}
	key, ok := parsed.(ed25519.PrivateKey)
	if !ok || len(key) != ed25519.PrivateKeySize {
		return nil, errors.Join(ErrSigner, err)
	}
	return signature.LoadSigner(key, crypto.Hash(0))
}

// RestrictQADirectory reapplies and verifies owner-only local permissions on a
// disposable QA key directory before a CLI loads its private key files.
func RestrictQADirectory(directory string) error {
	if directory == "" {
		return ErrInvalid
	}
	info, err := os.Lstat(directory)
	if err != nil || !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
		return ErrInvalid
	}
	return secureQADirectory(directory)
}

// WriteQABundle writes a newly generated disposable key set to a new directory.
// It refuses to overwrite an existing directory and writes private keys with
// owner-only permissions where the platform supports them.
func WriteQABundle(directory string, bundle *QABundle) error {
	if directory == "" || bundle == nil || len(bundle.Root) == 0 || len(bundle.PrivatePEM) == 0 {
		return ErrInvalid
	}
	absolute, err := filepath.Abs(directory)
	if err != nil {
		return err
	}
	if _, err = os.Lstat(absolute); err == nil {
		return ErrImmutable
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	parent := filepath.Dir(absolute)
	if err = os.MkdirAll(parent, 0700); err != nil {
		return err
	}
	temp, err := os.MkdirTemp(parent, ".motchi-qa-keys-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(temp)
	if err = secureQADirectory(temp); err != nil {
		return fmt.Errorf("restrict QA key directory before writing: %w", err)
	}
	if err = os.WriteFile(filepath.Join(temp, "root.json"), bundle.Root, 0600); err != nil {
		return err
	}
	for name, data := range bundle.PrivatePEM {
		if filepath.Base(name) != name || filepath.Ext(name) != ".pem" {
			return ErrInvalid
		}
		if err = os.WriteFile(filepath.Join(temp, name), data, 0600); err != nil {
			return err
		}
	}
	if err = os.WriteFile(filepath.Join(temp, "DISPOSABLE-QA-KEYS.txt"), []byte("Disposable local QA trust only. Never use for production or distribution.\n"), 0600); err != nil {
		return err
	}
	if err = secureQADirectory(temp); err != nil {
		return fmt.Errorf("verify QA key permissions: %w", err)
	}
	return os.Rename(temp, absolute)
}
