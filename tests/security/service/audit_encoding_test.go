package service_test

import (
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"strings"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestAuditRecordEncodingPreservesLegacyHashWithoutDecision pins the pre-fix
// canonical encoding: a record whose Decision reference is absent must hash
// exactly as it did before the Decision field existed. If the field is ever
// serialized unconditionally again, every prior record hash changes and this
// regression fails.
func TestAuditRecordEncodingPreservesLegacyHashWithoutDecision(t *testing.T) {
	event := svc.DiscordAudit{At: time.Unix(20, 0).UTC(), Actor: strings.Repeat("a", 32),
		Subject: strings.Repeat("b", 32), RequestID: strings.Repeat("c", 32),
		Action: "device.proof", Outcome: "deny", Reason: "bad_proof"}
	// The pre-Decision encoding omitted Decision entirely. Mirror it exactly so
	// the expected hash is computed from the legacy canonical bytes.
	type legacyEvent struct {
		ID                        uint64
		At                        time.Time
		RequestID, Actor, Subject string
		Action, Outcome, Reason   string
		Release                   [3]svc.AuditRelease
	}
	raw, err := json.Marshal(legacyEvent{ID: 1, At: event.At, RequestID: event.RequestID,
		Actor: event.Actor, Subject: event.Subject, Action: event.Action, Outcome: event.Outcome, Reason: event.Reason})
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	_, _ = h.Write([]byte("motchi.audit.v2\x00"))
	_, _ = h.Write(make([]byte, 32)) // zero previous digest for the first record
	_, _ = h.Write(raw)
	want := h.Sum(nil)

	audit := svc.NewMemoryAudit(16, svc.NewMemoryDenialJournal(16))
	if err := audit.Commit(t.Context(), []svc.DiscordAudit{event}, func() {}, nil); err != nil {
		t.Fatal(err)
	}
	got := audit.Image().Records[0].Hash
	if !bytes.Equal(got[:], want) {
		t.Fatalf("Decision-less record hash changed: got %x want %x", got, want)
	}
}

// TestAuditRecordEncodingKeepsDecisionWhenPresent ensures the compatibility fix
// does not drop the Decision reference from records that carry one.
func TestAuditRecordEncodingKeepsDecisionWhenPresent(t *testing.T) {
	event := svc.DiscordAudit{At: time.Unix(20, 0).UTC(), Actor: strings.Repeat("a", 32),
		Subject: strings.Repeat("b", 32), RequestID: strings.Repeat("c", 32),
		Action: "admin.devices/hwid-reset", Outcome: "allow", Reason: "fixture_decision",
		Decision: strings.Repeat("d", 32)}
	audit := svc.NewMemoryAudit(16, svc.NewMemoryDenialJournal(16))
	if err := audit.Commit(t.Context(), []svc.DiscordAudit{event}, func() {}, nil); err != nil {
		t.Fatal(err)
	}
	rec := audit.Image().Records[0]
	encoded, err := json.Marshal(rec.AuditEvent)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(encoded), `"Decision":"`+event.Decision+`"`) {
		t.Fatal("Decision reference was dropped from the canonical encoding")
	}
}
