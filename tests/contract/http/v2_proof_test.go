package http_test

import (
	"bytes"
	"crypto/ed25519"
	"crypto/sha256"
	"crypto/subtle"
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
	type browserCommitments struct{ Start, Confirm string }
	var fixtures struct {
		Golden []proofV2
		Tests  []struct {
			Name, Operation string
			Checks          []struct {
				Mutation string
				Status   int
				Resign   bool
			}
		}
		BrowserCommitments browserCommitments
		Callbacks          []struct {
			Name             string
			Steps            []callbackStep
			ClaimCommitments map[string]browserCommitments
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
			// The corpus's fixed signature checks byte layout. Binding cases use a
			// separate deterministic signer so every changed transcript can verify.
			seed := sha256.Sum256([]byte("Motchi contract test registered key"))
			signer := ed25519.NewKeyFromSeed(seed[:])
			for _, check := range v.Checks {
				if check.Resign {
					issued.Ed25519Public = base64.RawURLEncoding.EncodeToString(signer.Public().(ed25519.PublicKey))
					issued.Signature = base64.RawURLEncoding.EncodeToString(ed25519.Sign(signer, transcriptV2(t, issued)))
					break
				}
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
					claim.Predecessor = proofs["refresh"].Predecessor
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
				message := transcriptV2(t, claim)
				if check.Resign {
					claimSigner := signer
					if check.Mutation == "key" {
						other := sha256.Sum256([]byte("Motchi contract test alternate key"))
						claimSigner = ed25519.NewKeyFromSeed(other[:])
						claim.Ed25519Public = base64.RawURLEncoding.EncodeToString(claimSigner.Public().(ed25519.PublicKey))
						message = transcriptV2(t, claim)
					}
					claim.Signature = base64.RawURLEncoding.EncodeToString(ed25519.Sign(claimSigner, message))
					if !ed25519.Verify(decoded(t, claim.Ed25519Public), message, decoded(t, claim.Signature)) {
						t.Fatal("mismatch must have a valid signature for its claimed key")
					}
				}
				status := 401
				if !spent && now.Before(expires) && elapsed < 120 &&
					bytes.Equal(transcriptV2(t, issued), message) &&
					ed25519.Verify(decoded(t, claim.Ed25519Public), message, decoded(t, claim.Signature)) {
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
	for _, v := range fixtures.Callbacks {
		t.Run(v.Name, func(t *testing.T) {
			claims := make(map[string]*callbackTransaction)
			var browserCookie string
			for i, step := range v.Steps {
				tx := claims[step.Claim]
				if tx == nil {
					commitments, ok := v.ClaimCommitments[step.Claim]
					if !ok {
						commitments = fixtures.BrowserCommitments
					}
					tx = &callbackTransaction{phase: "pending", start: commitments.Start, confirm: commitments.Confirm}
					claims[step.Claim] = tx
				}
				if step.UseCurrentCookie {
					step.Browser = browserCookie
				}
				tx.retryAfter, tx.shownAccount, tx.shownClaimToken, tx.boundAccount, tx.issuedAccount = 0, "", "", "", ""
				status := tx.apply(step)
				if step.Event == "bind" && status == 303 {
					browserCookie = step.Browser
				} else if status == 204 {
					browserCookie = ""
				}
				if status != step.Status || tx.phase != step.Phase ||
					step.ClaimedCode != tx.claimed && step.Event == "poll" && status == 0 ||
					step.ShownAccount != tx.shownAccount || step.ShownClaimToken != tx.shownClaimToken ||
					step.BoundAccount != tx.boundAccount || step.IssuedAccount != tx.issuedAccount ||
					step.ProviderOutcome != "" && step.RetryAfter != tx.retryAfter {
					t.Fatalf("step %d %s: status %d, phase %s, claimed %q, shown %q, bound %q, issued %q, retry hint %d",
						i+1, step.Event, status, tx.phase, tx.claimed, tx.shownAccount, tx.boundAccount, tx.issuedAccount, tx.retryAfter)
				}
				if tx.phase != "staged" && tx.phase != "available" && tx.unclaimed != "" || tx.phase != "claimed" && tx.claimed != "" {
					t.Fatalf("step %d retained code in phase %s", i+1, tx.phase)
				}
				if tx.oauthToken != (tx.phase == "identifying") {
					t.Fatalf("step %d has unexpected OAuth token custody in phase %s", i+1, tx.phase)
				}
				if (tx.claimToken != "") != (tx.phase == "awaiting_approval") {
					t.Fatalf("step %d has unexpected decision token custody in phase %s", i+1, tx.phase)
				}
				if (tx.phase == "spent" || tx.phase == "denied" || tx.phase == "expired") && (tx.browser != "" || tx.account != "") {
					t.Fatalf("step %d retained browser binding or identity in terminal phase %s", i+1, tx.phase)
				}
			}
		})
	}
}

type callbackStep struct {
	Event, Phase, Code, ClaimedCode, Source, Browser, LocalCode         string
	OAuthError                                                          string `json:"error"`
	Account, ShownAccount, BoundAccount, IssuedAccount, ProviderOutcome string
	Claim, ClaimToken, ShownClaimToken                                  string
	Status, UTC, Mono, RetryAfter                                       int
	WrongState, BadProof, UseCurrentCookie                              bool
}

type callbackTransaction struct {
	phase, browser, unclaimed, claimed                 string
	start, confirm                                     string
	account, shownAccount, boundAccount, issuedAccount string
	claimToken, shownClaimToken                        string
	retryAfter                                         int
	oauthToken                                         bool
}

func matchesBrowserCommitment(domain, code, commitment string) bool {
	digest := sha256.Sum256([]byte(domain + code))
	got := base64.RawURLEncoding.EncodeToString(digest[:])
	return subtle.ConstantTimeCompare([]byte(got), []byte(commitment)) == 1
}

func (tx *callbackTransaction) terminate(phase string) {
	tx.phase, tx.browser, tx.unclaimed, tx.claimed, tx.account = phase, "", "", "", ""
	tx.claimToken = ""
	tx.oauthToken = false
}

func providerFailureStatus(outcome string) (status, retryAfter int) {
	switch outcome {
	case "timeout", "dns_failure", "tls_failure", "connection_reset", "truncated_body", "rate_limited", "server_error":
		return 503, 10
	case "refused_redirect", "malformed_response", "denied":
		return 401, 0
	default:
		return -1, 0
	}
}

func (tx *callbackTransaction) failProvider(outcome string) int {
	tx.terminate("spent")
	status, retryAfter := providerFailureStatus(outcome)
	tx.retryAfter = retryAfter
	return status
}

func (tx *callbackTransaction) apply(s callbackStep) int {
	expired := s.UTC >= 120 || s.Mono >= 120
	if s.Event == "restart" {
		tx.terminate("expired")
		return 0
	}
	if expired {
		switch tx.phase {
		case "pending", "staged", "available":
			tx.terminate("expired")
		case "claimed", "identifying", "awaiting_approval", "approved", "issuing":
			tx.terminate("spent")
		}
	}
	switch s.Event {
	case "tick":
		return 0
	case "bind":
		if tx.phase != "pending" || tx.browser != "" || s.Browser == "" || !matchesBrowserCommitment("MOTCHI-DISCORD-START-V2:", s.LocalCode, tx.start) {
			return 401
		}
		tx.browser = s.Browser
		return 303
	case "callback":
		if s.Code == "" && s.OAuthError != "access_denied" || s.Code != "" && s.OAuthError != "" {
			return 400
		}
		if !s.WrongState && tx.browser != "" && s.Browser == tx.browser && tx.phase == "pending" {
			if s.OAuthError == "access_denied" {
				tx.terminate("denied")
			} else {
				tx.phase, tx.unclaimed = "staged", s.Code
			}
		}
		return 303
	case "confirm":
		if tx.phase != "staged" || s.Browser != tx.browser {
			return 401
		}
		if !matchesBrowserCommitment("MOTCHI-DISCORD-CONFIRM-V2:", s.LocalCode, tx.confirm) {
			tx.terminate("denied")
			return 401
		}
		tx.phase = "available"
		return 200
	case "view":
		if tx.phase == "awaiting_approval" && tx.browser == s.Browser {
			tx.shownAccount, tx.shownClaimToken = tx.account, tx.claimToken
		}
		return 200
	case "approve", "reject":
		if tx.phase != "awaiting_approval" || tx.browser != s.Browser {
			return 401
		}
		if subtle.ConstantTimeCompare([]byte(s.ClaimToken), []byte(tx.claimToken)) != 1 {
			return 401
		}
		if tx.account != s.Account {
			tx.terminate("spent")
			return 401
		}
		if s.Event == "reject" {
			tx.terminate("spent")
			return 204
		}
		tx.phase, tx.browser, tx.claimToken = "approved", "", ""
		return 204
	case "poll":
		if s.BadProof || expired {
			return 401
		}
		switch tx.phase {
		case "pending", "staged", "awaiting_approval":
			return 202
		case "available":
			tx.phase, tx.claimed, tx.unclaimed = "claimed", tx.unclaimed, ""
			return 0 // Code claimed and challenge spent before external work.
		case "approved":
			tx.phase = "issuing"
			return 0
		default:
			return 401
		}
	case "redeem":
		if tx.phase != "claimed" {
			return 401
		}
		if s.ProviderOutcome != "" {
			return tx.failProvider(s.ProviderOutcome)
		}
		tx.phase, tx.claimed, tx.oauthToken = "identifying", "", true
		return 0
	case "identify":
		if tx.phase != "identifying" {
			return 401
		}
		if s.ProviderOutcome != "" {
			return tx.failProvider(s.ProviderOutcome)
		}
		if !validDiscordID(s.Account) {
			return tx.failProvider("malformed_response")
		}
		if !canonicalBrowserToken(s.ClaimToken) {
			return -1
		}
		tx.phase, tx.oauthToken, tx.account = "awaiting_approval", false, s.Account
		tx.claimToken = s.ClaimToken
		return 202
	case "finish":
		if tx.phase != "issuing" {
			return 401
		}
		if s.ProviderOutcome != "" {
			return tx.failProvider(s.ProviderOutcome)
		}
		tx.boundAccount, tx.issuedAccount = tx.account, tx.account
		tx.terminate("spent")
		return 201
	default:
		return -1
	}
}

func flipped(t *testing.T, s string) string {
	t.Helper()
	b := decoded(t, s)
	b[0] ^= 1
	return base64.RawURLEncoding.EncodeToString(b)
}
