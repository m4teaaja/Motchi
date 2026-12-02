package tuf

import (
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"testing"
	"time"

	"github.com/sigstore/sigstore/pkg/signature"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

func TestStrictSignaturesKeepDistinctThreshold(t *testing.T) {
	root := metadata.Root(time.Now().Add(time.Hour))
	timestamp := metadata.Timestamp(time.Now().Add(time.Hour))
	for i := 0; i < 2; i++ {
		public, private, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		key, err := metadata.KeyFromPublicKey(public)
		if err != nil {
			t.Fatal(err)
		}
		if err := root.Signed.AddKey(key, metadata.TIMESTAMP); err != nil {
			t.Fatal(err)
		}
		signer, err := signature.LoadSigner(private, crypto.Hash(0))
		if err != nil {
			t.Fatal(err)
		}
		if _, err := timestamp.Sign(signer); err != nil {
			t.Fatal(err)
		}
	}
	// The invalid signature remains in the original envelope but must not
	// count. The other authorized signature is sufficient at threshold one.
	signatures := timestamp.Signatures
	signatures[0].Signature[0] ^= 0x80
	clear(signatures[0].Signature[32:])
	signatures[0].Signature[63] = 0xff
	if err := root.VerifyDelegate(metadata.TIMESTAMP, timestamp); err != nil {
		t.Fatal(err)
	}
	if err := requireStrictRootSignatures(root, metadata.TIMESTAMP, timestamp); err != nil {
		t.Fatal(err)
	}
	if len(timestamp.Signatures) != 2 || timestamp.Signatures[0].Signature[63] != 0xff {
		t.Fatal("strict verification altered the original envelope")
	}
	root.Signed.Roles[metadata.TIMESTAMP].Threshold = 2
	var threshold *metadata.ErrUnsignedMetadata
	if err := requireStrictRootSignatures(root, metadata.TIMESTAMP, timestamp); !errors.As(err, &threshold) {
		t.Fatalf("want threshold error, got %v", err)
	}
}
