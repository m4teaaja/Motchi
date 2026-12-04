package native_state

import "testing"

type publicationPhase string

const (
	publicationLockLoad       publicationPhase = "lock-load"
	publicationPolicyAccept   publicationPhase = "policy-accept"
	publicationPolicyInput    publicationPhase = "policy-invalid-input"
	publicationPolicyBinding  publicationPhase = "policy-binding-mismatch"
	publicationPolicyRollback publicationPhase = "policy-rollback"
	publicationPolicyClock    publicationPhase = "policy-clock-untrusted"
	publicationPolicyExpiry   publicationPhase = "policy-expired"
	publicationTempReady      publicationPhase = "temp-write-flush"
	publicationTempFailure    publicationPhase = "temp-write-flush-failure"
	publicationPrecheck       publicationPhase = "pre-replace-checks"
	publicationTimeout        publicationPhase = "pre-replace-timeout"
	publicationIdentityChange publicationPhase = "pre-replace-identity-change"
	publicationClockFailure   publicationPhase = "pre-replace-clock-untrusted"
	publicationExpiry         publicationPhase = "pre-replace-expired"
	publicationBoundary       publicationPhase = "boundary-entry"
	publicationReplaceFailed  publicationPhase = "replacement-reported-failure"
	publicationReopenFailed   publicationPhase = "replacement-complete-reopen-failed"
	publicationMismatch       publicationPhase = "reopen-mismatch"
	publicationExactClock     publicationPhase = "exact-reopen-clock-untrusted"
	publicationExactExpired   publicationPhase = "exact-reopen-expired"
	publicationExactValid     publicationPhase = "exact-reopen-valid"
)

type publicationOutcome struct {
	result        string
	authoritative string
	offer         bool
	next          string
}

type enrollmentPublication string

const (
	enrollmentNonePhase   enrollmentPublication = ""
	enrollmentMarkerPhase enrollmentPublication = "marker"
	enrollmentRecordPhase enrollmentPublication = "record"
)

func enrollmentBytes(enrollment enrollmentPublication, committed string) string {
	switch enrollment {
	case enrollmentMarkerPhase:
		if committed == "old" {
			committed = "absent"
		} else if committed == "old or intended" || committed == "intended but unconfirmed" {
			committed = "absent or intended"
		} else if committed == "reopened but unproven" {
			committed = "absent or present, unproven"
		}
		return "marker=" + committed + "; record=absent"
	case enrollmentRecordPhase:
		if committed == "old" {
			committed = "absent"
		} else if committed == "old or intended" || committed == "intended but unconfirmed" {
			committed = "absent or intended"
		} else if committed == "reopened but unproven" {
			committed = "absent or present, unproven"
		}
		return "marker=committed; record=" + committed
	default:
		return "record=" + committed
	}
}

// classifyPublicationOutcome is a test-only model example; it does not prove
// publication behavior at a provider or store boundary.
func classifyPublicationOutcome(phase publicationPhase, enrollment enrollmentPublication) publicationOutcome {
	switch phase {
	case publicationLockLoad:
		return publicationOutcome{"CONTINUE", enrollmentBytes(enrollment, "old"), false, "evaluate policy under the retained lock"}
	case publicationPolicyAccept:
		return publicationOutcome{"CONTINUE", enrollmentBytes(enrollment, "old"), false, "write intended canonical bytes to the temporary file"}
	case publicationPolicyInput:
		return publicationOutcome{"INVALID_INPUT", enrollmentBytes(enrollment, "old"), false, "release transaction; do not publish"}
	case publicationPolicyBinding:
		return publicationOutcome{"STATE_BINDING", enrollmentBytes(enrollment, "old"), false, "release transaction; do not publish"}
	case publicationPolicyRollback:
		return publicationOutcome{"ROLLBACK", enrollmentBytes(enrollment, "old"), false, "release transaction; do not publish"}
	case publicationPolicyClock:
		return publicationOutcome{"CLOCK_UNTRUSTED", enrollmentBytes(enrollment, "old"), false, "release transaction; do not publish"}
	case publicationPolicyExpiry:
		return publicationOutcome{"EXPIRED", enrollmentBytes(enrollment, "old"), false, "release transaction; do not publish"}
	case publicationTempReady:
		return publicationOutcome{"CONTINUE", enrollmentBytes(enrollment, "old"), false, "run pre-replacement checks"}
	case publicationTempFailure:
		return publicationOutcome{"STATE_IO", enrollmentBytes(enrollment, "old"), false, "release transaction; do not replace"}
	case publicationPrecheck:
		return publicationOutcome{"CONTINUE", enrollmentBytes(enrollment, "old"), false, "enter atomic replacement under the retained lock"}
	case publicationTimeout:
		return publicationOutcome{"STATE_TIMEOUT", enrollmentBytes(enrollment, "old"), false, "release transaction; do not replace"}
	case publicationIdentityChange:
		return publicationOutcome{"STATE_CORRUPT", enrollmentBytes(enrollment, "old"), false, "release failed transaction; reload before any separately authorized attempt"}
	case publicationClockFailure:
		return publicationOutcome{"CLOCK_UNTRUSTED", enrollmentBytes(enrollment, "old"), false, "release transaction; do not replace"}
	case publicationExpiry:
		return publicationOutcome{"EXPIRED", enrollmentBytes(enrollment, "old"), false, "release transaction; do not replace"}
	case publicationBoundary:
		return publicationOutcome{"PUBLISHING", enrollmentBytes(enrollment, "old"), false, "invoke the replacement primitive once; do not claim rollback"}
	case publicationReplaceFailed:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", enrollmentBytes(enrollment, "old or intended"), false, "reopen once under the same lock for diagnosis, then release and require separately trusted recovery; never offer or retry"}
	case publicationReopenFailed:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", enrollmentBytes(enrollment, "intended but unconfirmed"), false, "release transaction and require separately trusted recovery; do not retry"}
	case publicationMismatch:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", enrollmentBytes(enrollment, "reopened but unproven"), false, "release transaction and require separately trusted recovery; do not retry or use either snapshot"}
	case publicationExactClock:
		return publicationOutcome{"CLOCK_UNTRUSTED", enrollmentBytes(enrollment, "intended"), false, "retain commit; release transaction; later reload under trusted time; do not retry enrollment"}
	case publicationExactExpired:
		return publicationOutcome{"EXPIRED", enrollmentBytes(enrollment, "intended"), false, "retain commit; release transaction; later reload under current trusted time; do not retry enrollment"}
	case publicationExactValid:
		next := "return success and release transaction"
		offer := true
		if enrollment == enrollmentMarkerPhase {
			offer = false
			next = "begin separate record publication from a fresh locked load; marker alone does not enroll"
		}
		return publicationOutcome{"SUCCESS", enrollmentBytes(enrollment, "intended"), offer, next}
	default:
		panic("unhandled publication phase: " + phase)
	}
}

// TestPublicationOutcome exercises representative model examples only; it is
// not evidence that a provider or store follows the publication contract.
func TestPublicationOutcome(t *testing.T) {
	tests := []struct {
		name       string
		phase      publicationPhase
		enrollment enrollmentPublication
		want       publicationOutcome
	}{
		{"pre-replace identity change", publicationIdentityChange, enrollmentNonePhase, publicationOutcome{"STATE_CORRUPT", "record=old", false, "release failed transaction; reload before any separately authorized attempt"}},
		{"replacement failure is uncertain", publicationReplaceFailed, enrollmentNonePhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "record=old or intended", false, "reopen once under the same lock for diagnosis, then release and require separately trusted recovery; never offer or retry"}},
		{"exact reopen expiry retains commit", publicationExactExpired, enrollmentNonePhase, publicationOutcome{"EXPIRED", "record=intended", false, "retain commit; release transaction; later reload under current trusted time; do not retry enrollment"}},
		{"marker success does not enroll", publicationExactValid, enrollmentMarkerPhase, publicationOutcome{"SUCCESS", "marker=intended; record=absent", false, "begin separate record publication from a fresh locked load; marker alone does not enroll"}},
		{"record success permits offer", publicationExactValid, enrollmentRecordPhase, publicationOutcome{"SUCCESS", "marker=committed; record=intended", true, "return success and release transaction"}},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := classifyPublicationOutcome(tt.phase, tt.enrollment); got != tt.want {
				t.Fatalf("classifyPublicationOutcome() = %#v, want %#v", got, tt.want)
			}
		})
	}
}
