package service_test

import (
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

type proofGolden struct {
	Issuer, Audience, Operation, ID, Nonce, State, Expiry, Ed25519Public, Context, Transcript, Signature, Verifier, Predecessor string
}

func decodedBrowser(t *testing.T, s string) []byte {
	t.Helper()
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	if err != nil || b64(b) != s {
		t.Fatal("noncanonical golden field")
	}
	return b
}

func proofMessage(t *testing.T, p proofGolden) []byte {
	t.Helper()
	var encoded []byte
	for _, part := range [][]byte{[]byte("MOTCHI-DEVICE-PROOF-V2"), []byte(p.Issuer), []byte(p.Audience), []byte(p.Operation),
		decodedBrowser(t, p.ID), decodedBrowser(t, p.Nonce), decodedBrowser(t, p.State), []byte(p.Expiry), decodedBrowser(t, p.Ed25519Public), decodedBrowser(t, p.Context)} {
		encoded = binary.BigEndian.AppendUint16(encoded, uint16(len(part)))
		encoded = append(encoded, part...)
	}
	return encoded
}

func (p proofGolden) request() string {
	return jsonText(map[string]string{"challengeId": p.ID, "state": p.State, "devicePublicKey": p.Ed25519Public,
		"deviceProof": p.Signature, "pkceVerifier": p.Verifier, "hwidSignal": "qa-disposable-proof"})
}

func TestDiscordProofGoldens(t *testing.T) {
	f := loadBrowserGolden[struct {
		Golden []proofGolden
		Tests  []struct {
			Name, Operation string
			Checks          []struct {
				Mutation string
				Status   int
				Resign   bool
			}
		}
	}](t, "proofs")
	var issued proofGolden
	for _, p := range f.Golden {
		if p.Operation == "discord" {
			issued = p
		}
	}
	if hex.EncodeToString(proofMessage(t, issued)) != issued.Transcript {
		t.Fatal("fixed proof transcript mismatch")
	}
	count := 0
	for _, v := range f.Tests {
		if v.Operation != "discord" {
			continue
		}
		count++
		t.Run(v.Name, func(t *testing.T) {
			h := newBrowserTest(t, false)
			base := issued
			var signer ed25519.PrivateKey
			for _, check := range v.Checks {
				if check.Resign {
					seed := sha256.Sum256([]byte("Motchi contract test registered key"))
					signer = ed25519.NewKeyFromSeed(seed[:])
					base.Ed25519Public = b64(signer.Public().(ed25519.PublicKey))
					base.Signature = b64(ed25519.Sign(signer, proofMessage(t, base)))
					break
				}
			}
			c := h.create(qaStartCode, qaConfirmCode)
			// Seed fixed fixture bytes into the store. The actual handlers
			// perform binding, redemption, approval and every proof check.
			nonce, key := decodedBrowser(t, base.Nonce), decodedBrowser(t, base.Ed25519Public)
			h.repo.mu.Lock()
			row := h.repo.browser[c.ID]
			delete(h.repo.browser, c.ID)
			c.ID, c.State, c.Nonce, c.Expiry = base.ID, base.State, base.Nonce, base.Expiry
			row.ID, row.State, row.Nonce = base.ID, base.State, nonce
			row.Issuer, row.Audience, row.PublicKey = base.Issuer, base.Audience, [32]byte(key)
			h.repo.browser[c.ID] = row
			h.repo.mu.Unlock()
			h.bind(c, c.start, 303)
			h.callback(c, "fixture-proof-code", c.cookie)
			h.check(h.request("POST", qaConfirm, "code="+c.confirm, c.cookie), 200)
			h.check(h.request("POST", qaPoll, base.request(), ""), 202)
			c.token = h.view(c.cookie, qaAccount)
			h.check(h.request("POST", qaConfirm, "claimToken="+c.token+"&approve="+qaAccount, c.cookie), 204)
			for _, check := range v.Checks {
				candidate := mutatedProof(t, h, base, check.Mutation, signer, check.Resign)
				w := h.request("POST", qaPoll, candidate.request(), "")
				h.check(w, check.Status)
				if check.Status == 201 {
					h.issued(w, c, qaAccount, false)
				}
			}
		})
	}
	if count != 24 {
		t.Fatalf("replayed %d Discord Ed25519 goldens", count)
	}
}

func mutatedProof(t *testing.T, h *browserTest, p proofGolden, mutation string, signer ed25519.PrivateKey, resign bool) proofGolden {
	t.Helper()
	switch mutation {
	case "issuer":
		p.Issuer = "other.issuer"
	case "audience":
		p.Audience = "other.audience"
	case "operation":
		p.Operation = "refresh"
	case "id":
		p.ID = b64(make([]byte, 16))
	case "nonce":
		p.Nonce = sha64("wrong nonce")
	case "state":
		p.State = sha64("wrong state")
	case "expiry":
		p.Expiry = "2026-11-30T12:02:01Z"
	case "key":
		p.Ed25519Public = sha64("wrong key")
	case "verifier":
		p.Verifier = "b" + p.Verifier[1:]
		p.Context = sha64(p.Verifier)
	case "signature":
		p.Signature = b64(make([]byte, 64))
	case "before":
		utc, mono := 119, 119
		h.clock.set(&utc, &mono)
	case "equality":
		utc, mono := 120, 119
		h.clock.set(&utc, &mono)
	case "accept", "replay":
	default:
		t.Fatalf("unhandled proof mutation %s", mutation)
	}
	if resign {
		if mutation == "key" {
			seed := sha256.Sum256([]byte("Motchi contract test alternate key"))
			signer = ed25519.NewKeyFromSeed(seed[:])
			p.Ed25519Public = b64(signer.Public().(ed25519.PublicKey))
		}
		p.Signature = b64(ed25519.Sign(signer, proofMessage(t, p)))
	} else if mutation == "issuer" || mutation == "audience" || mutation == "operation" || mutation == "nonce" || mutation == "expiry" {
		// These fields are implicit on the wire and change its signature.
		p.Signature = b64(make([]byte, 64))
	}
	return p
}

func TestDiscordPayloadGoldens(t *testing.T) {
	type vector struct{ Name, Schema, JSON, Error string }
	vectors := loadBrowserGolden[[]vector](t, "json")
	count := 0
	for _, v := range vectors {
		if v.Schema != "DiscordExchange" && v.Schema != "Challenge" && v.Schema != "Session" && (v.Schema != "ChallengeRequest" || strings.HasPrefix(v.Name, "challenge-refresh")) {
			continue
		}
		count++
		t.Run(v.Name, func(t *testing.T) {
			h := newBrowserTest(t, false)
			switch v.Schema {
			case "ChallengeRequest":
				want := 201
				if v.Error != "" {
					want = 400
				}
				h.check(h.request("POST", qaChallenge, v.JSON, ""), want)
			case "Challenge":
				c := h.create(qaStartCode, qaConfirmCode)
				_, err := time.Parse(time.RFC3339, c.Expiry)
				if err != nil || c.Expiry != "2026-11-30T12:02:00Z" || len(decodedBrowser(t, c.ID)) != 16 || len(decodedBrowser(t, c.Nonce)) != 32 || len(decodedBrowser(t, c.State)) != 32 {
					t.Fatal("generated challenge differs from wire schema")
				}
			case "DiscordExchange":
				var fields map[string]any
				if err := json.Unmarshal([]byte(v.JSON), &fields); err != nil {
					t.Fatal(err)
				}
				verifier, _ := fields["pkceVerifier"].(string)
				c := h.createWithVerifier(qaStartCode, qaConfirmCode, verifier)
				valid := h.proof(c, nil, false)
				for _, name := range []string{"challengeId", "state", "devicePublicKey", "deviceProof"} {
					if _, ok := fields[name]; ok {
						fields[name] = valid[name]
					}
				}
				want := 202
				if v.Error != "" {
					want = 400
				}
				h.check(h.request("POST", qaPoll, jsonText(fields), ""), want)
			case "Session":
				var expected svc.AuthResult
				if err := json.Unmarshal([]byte(v.JSON), &expected); err != nil {
					t.Fatal(err)
				}
				remember := expected.RefreshToken != ""
				c := h.approved(&remember)
				w := h.request("POST", qaPoll, jsonText(h.proof(c, &remember, false)), "")
				h.check(w, 201)
				h.issued(w, c, expected.Account, remember)
			}
		})
	}
	if count != 24 {
		t.Fatalf("replayed %d A3 payload goldens", count)
	}
}
