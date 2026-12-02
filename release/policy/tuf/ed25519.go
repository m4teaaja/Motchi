package tuf

import (
	"bytes"
	"crypto/ed25519"

	"filippo.io/edwards25519"
	"github.com/theupdateframework/go-tuf/v2/metadata"
)

var inverseCofactor = func() *edwards25519.Scalar {
	var eight [32]byte
	eight[0] = 8
	scalar, err := new(edwards25519.Scalar).SetCanonicalBytes(eight[:])
	if err != nil {
		panic("Ed25519 cofactor must be a canonical scalar")
	}
	return new(edwards25519.Scalar).Invert(scalar)
}()

func primeOrderPoint(encoded []byte) bool {
	point, err := new(edwards25519.Point).SetBytes(encoded)
	if err != nil || !bytes.Equal(point.Bytes(), encoded) || point.Equal(edwards25519.NewIdentityPoint()) == 1 {
		return false
	}
	// Project into the prime-order subgroup. Multiplying by the cofactor
	// removes torsion; multiplying by its inverse modulo L restores the
	// prime-order component. Equality excludes points with mixed order.
	projected := new(edwards25519.Point).MultByCofactor(point)
	projected.ScalarMult(inverseCofactor, projected)
	return projected.Equal(point) == 1
}

// AdmitsEd25519Key reports whether a public key is eligible for a release role.
func AdmitsEd25519Key(key ed25519.PublicKey) bool {
	return len(key) == ed25519.PublicKeySize && primeOrderPoint(key)
}

// AdmitsEd25519Signature checks signature encoding and point eligibility.
// Callers still verify the signature against the authorized key and message.
func AdmitsEd25519Signature(signature []byte) bool {
	if len(signature) != ed25519.SignatureSize || !primeOrderPoint(signature[:32]) {
		return false
	}
	_, err := new(edwards25519.Scalar).SetCanonicalBytes(signature[32:])
	return err == nil
}

// requireStrictSignatures follows successful upstream verification of the full
// envelope. If it contains an ineligible signature, verify the threshold with
// only eligible signatures using a copy. The original signed object, duplicate
// checks, wire bytes, length and hashes remain in the upstream path.
func requireStrictSignatures[D, S metadata.Roles](delegator *metadata.Metadata[D], role string, ids []string, signed *metadata.Metadata[S]) error {
	authorized := make(map[string]bool, len(ids))
	for _, id := range ids {
		authorized[id] = true
	}
	var eligible []metadata.Signature
	for _, signature := range signed.Signatures {
		if !authorized[signature.KeyID] || AdmitsEd25519Signature(signature.Signature) {
			eligible = append(eligible, signature)
		}
	}
	if len(eligible) == len(signed.Signatures) {
		return nil
	}
	filtered := *signed
	filtered.Signatures = eligible
	return delegator.VerifyDelegate(role, &filtered)
}

func requireStrictRootSignatures[S metadata.Roles](root *metadata.Metadata[metadata.RootType], role string, signed *metadata.Metadata[S]) error {
	return requireStrictSignatures(root, role, root.Signed.Roles[role].KeyIDs, signed)
}

func requireStrictChannelSignatures(targets *metadata.Metadata[metadata.TargetsType], channel string, signed *metadata.Metadata[metadata.TargetsType]) error {
	for _, role := range targets.Signed.Delegations.Roles {
		if role.Name == channel {
			return requireStrictSignatures(targets, channel, role.KeyIDs, signed)
		}
	}
	return ErrMetadata
}
