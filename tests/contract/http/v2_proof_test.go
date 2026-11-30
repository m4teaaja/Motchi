package http_test

import (
	"bytes"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"testing"
	"time"
)

type proofV2 struct {
	Issuer, Audience, Operation, ID, Nonce, State, Expiry, Ed25519Public, Context, Transcript, Signature, Verifier, Predecessor string
}

func decoded(t *testing.T, s string) []byte {
	t.Helper()
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func transcriptV2(t *testing.T, p proofV2) []byte {
	t.Helper()
	parts := [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(p.Issuer), []byte(p.Audience), []byte(p.Operation),
		decoded(t, p.ID), decoded(t, p.Nonce), decoded(t, p.State), []byte(p.Expiry), decoded(t, p.Ed25519Public), decoded(t, p.Context)}
	var message bytes.Buffer
	for _, b := range parts {
		_ = binary.Write(&message, binary.BigEndian, uint16(len(b)))
		message.Write(b)
	}
	return message.Bytes()
}

func proofContext(t *testing.T, p proofV2) string {
	t.Helper()
	value := []byte(p.Verifier)
	if p.Operation == "refresh" {
		value = decoded(t, p.Predecessor)
	}
	digest := sha256.Sum256(value)
	return base64.RawURLEncoding.EncodeToString(digest[:])
}

func TestV2ProofGoldens(t *testing.T) {
	var fixtures struct {
		Golden []proofV2
		Tests  []struct {
			Name, Operation string
			Checks          []struct {
				Mutation string
				Status   int
			}
		}
	}
	v2Fixtures(t, "proofs", &fixtures)
	proofs := map[string]proofV2{}
	for _, p := range fixtures.Golden {
		if got := proofContext(t, p); got != p.Context {
			t.Fatalf("%s context %s, want %s", p.Operation, got, p.Context)
		}
		message := transcriptV2(t, p)
		if got := hex.EncodeToString(message); got != p.Transcript {
			t.Fatalf("%s transcript %s, want %s", p.Operation, got, p.Transcript)
		}
		if !ed25519.Verify(decoded(t, p.Ed25519Public), message, decoded(t, p.Signature)) {
			t.Fatalf("%s golden signature is invalid", p.Operation)
		}
		proofs[p.Operation] = p
	}
	for _, v := range fixtures.Tests {
		t.Run(v.Name, func(t *testing.T) {
			issued, ok := proofs[v.Operation]
			if !ok {
				t.Fatal("missing proof for operation")
			}
			expires, err := time.Parse(time.RFC3339, issued.Expiry)
			if err != nil {
				t.Fatal(err)
			}
			spent := false
			for _, check := range v.Checks {
				claim := issued
				now, elapsed := expires.Add(-time.Minute), 60
				switch check.Mutation {
				case "issuer":
					claim.Issuer = "other.issuer"
				case "audience":
					claim.Audience = "other.audience"
				case "operation":
					claim.Operation = "refresh"
				case "id":
					claim.ID = flipped(t, claim.ID)
				case "nonce":
					claim.Nonce = flipped(t, claim.Nonce)
				case "state":
					claim.State = flipped(t, claim.State)
				case "expiry":
					claim.Expiry = expires.Add(time.Second).Format(time.RFC3339)
				case "key":
					claim.Ed25519Public = flipped(t, claim.Ed25519Public)
				case "verifier":
					claim.Verifier = "b" + claim.Verifier[1:]
				case "predecessor":
					claim.Predecessor = flipped(t, claim.Predecessor)
				case "signature":
					claim.Signature = flipped(t, claim.Signature)
				case "before":
					now, elapsed = expires.Add(-time.Second), 119
				case "equality":
					now, elapsed = expires, 119
				case "monotonic":
					elapsed = 120
				case "accept", "replay":
				default:
					t.Fatalf("unknown mutation %q", check.Mutation)
				}
				claim.Context = proofContext(t, claim)
				status := 401
				if !spent && now.Before(expires) && elapsed < 120 &&
					ed25519.Verify(decoded(t, issued.Ed25519Public), transcriptV2(t, claim), decoded(t, claim.Signature)) {
					spent = true
					status = 201
					if issued.Operation == "refresh" {
						status = 200
					}
				}
				if status != check.Status {
					t.Fatalf("%s: got %d, want %d", check.Mutation, status, check.Status)
				}
			}
		})
	}
}

func flipped(t *testing.T, s string) string {
	t.Helper()
	b := decoded(t, s)
	b[0] ^= 1
	return base64.RawURLEncoding.EncodeToString(b)
}
