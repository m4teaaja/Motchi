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

func TestPublicationOutcome(t *testing.T) {
	tests := []struct {
		name       string
		phase      publicationPhase
		enrollment enrollmentPublication
		want       publicationOutcome
	}{
		{"lock-load", publicationLockLoad, enrollmentNonePhase, publicationOutcome{"CONTINUE", "record=old", false, "evaluate policy under the retained lock"}},
		{"marker lock-load", publicationLockLoad, enrollmentMarkerPhase, publicationOutcome{"CONTINUE", "marker=absent; record=absent", false, "evaluate policy under the retained lock"}},
		{"record lock-load", publicationLockLoad, enrollmentRecordPhase, publicationOutcome{"CONTINUE", "marker=committed; record=absent", false, "evaluate policy under the retained lock"}},
		{"policy accepted", publicationPolicyAccept, enrollmentNonePhase, publicationOutcome{"CONTINUE", "record=old", false, "write intended canonical bytes to the temporary file"}},
		{"marker policy accepted", publicationPolicyAccept, enrollmentMarkerPhase, publicationOutcome{"CONTINUE", "marker=absent; record=absent", false, "write intended canonical bytes to the temporary file"}},
		{"record policy accepted", publicationPolicyAccept, enrollmentRecordPhase, publicationOutcome{"CONTINUE", "marker=committed; record=absent", false, "write intended canonical bytes to the temporary file"}},
		{"policy invalid input", publicationPolicyInput, enrollmentNonePhase, publicationOutcome{"INVALID_INPUT", "record=old", false, "release transaction; do not publish"}},
		{"policy binding mismatch", publicationPolicyBinding, enrollmentNonePhase, publicationOutcome{"STATE_BINDING", "record=old", false, "release transaction; do not publish"}},
		{"policy rollback", publicationPolicyRollback, enrollmentNonePhase, publicationOutcome{"ROLLBACK", "record=old", false, "release transaction; do not publish"}},
		{"policy clock failure", publicationPolicyClock, enrollmentNonePhase, publicationOutcome{"CLOCK_UNTRUSTED", "record=old", false, "release transaction; do not publish"}},
		{"policy expiry", publicationPolicyExpiry, enrollmentNonePhase, publicationOutcome{"EXPIRED", "record=old", false, "release transaction; do not publish"}},
		{"temp write and flush", publicationTempReady, enrollmentNonePhase, publicationOutcome{"CONTINUE", "record=old", false, "run pre-replacement checks"}},
		{"marker temp write and flush", publicationTempReady, enrollmentMarkerPhase, publicationOutcome{"CONTINUE", "marker=absent; record=absent", false, "run pre-replacement checks"}},
		{"record temp write and flush", publicationTempReady, enrollmentRecordPhase, publicationOutcome{"CONTINUE", "marker=committed; record=absent", false, "run pre-replacement checks"}},
		{"temp write failure", publicationTempFailure, enrollmentNonePhase, publicationOutcome{"STATE_IO", "record=old", false, "release transaction; do not replace"}},
		{"pre-replace checks pass", publicationPrecheck, enrollmentNonePhase, publicationOutcome{"CONTINUE", "record=old", false, "enter atomic replacement under the retained lock"}},
		{"marker pre-replace checks pass", publicationPrecheck, enrollmentMarkerPhase, publicationOutcome{"CONTINUE", "marker=absent; record=absent", false, "enter atomic replacement under the retained lock"}},
		{"record pre-replace checks pass", publicationPrecheck, enrollmentRecordPhase, publicationOutcome{"CONTINUE", "marker=committed; record=absent", false, "enter atomic replacement under the retained lock"}},
		{"pre-replace timeout", publicationTimeout, enrollmentNonePhase, publicationOutcome{"STATE_TIMEOUT", "record=old", false, "release transaction; do not replace"}},
		{"pre-replace identity change", publicationIdentityChange, enrollmentNonePhase, publicationOutcome{"STATE_CORRUPT", "record=old", false, "release failed transaction; reload before any separately authorized attempt"}},
		{"pre-replace clock failure", publicationClockFailure, enrollmentNonePhase, publicationOutcome{"CLOCK_UNTRUSTED", "record=old", false, "release transaction; do not replace"}},
		{"pre-replace expiry", publicationExpiry, enrollmentNonePhase, publicationOutcome{"EXPIRED", "record=old", false, "release transaction; do not replace"}},
		{"boundary entry", publicationBoundary, enrollmentNonePhase, publicationOutcome{"PUBLISHING", "record=old", false, "invoke the replacement primitive once; do not claim rollback"}},
		{"marker boundary entry", publicationBoundary, enrollmentMarkerPhase, publicationOutcome{"PUBLISHING", "marker=absent; record=absent", false, "invoke the replacement primitive once; do not claim rollback"}},
		{"record boundary entry", publicationBoundary, enrollmentRecordPhase, publicationOutcome{"PUBLISHING", "marker=committed; record=absent", false, "invoke the replacement primitive once; do not claim rollback"}},
		{"replacement reports failure", publicationReplaceFailed, enrollmentNonePhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "record=old or intended", false, "reopen once under the same lock for diagnosis, then release and require separately trusted recovery; never offer or retry"}},
		{"replacement reports failure even when reopen could be exact", publicationReplaceFailed, enrollmentRecordPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=committed; record=absent or intended", false, "reopen once under the same lock for diagnosis, then release and require separately trusted recovery; never offer or retry"}},
		{"marker replacement reports failure", publicationReplaceFailed, enrollmentMarkerPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=absent or intended; record=absent", false, "reopen once under the same lock for diagnosis, then release and require separately trusted recovery; never offer or retry"}},
		{"completed replacement reopen fails", publicationReopenFailed, enrollmentNonePhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "record=intended but unconfirmed", false, "release transaction and require separately trusted recovery; do not retry"}},
		{"marker replacement reopen fails", publicationReopenFailed, enrollmentMarkerPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=absent or intended; record=absent", false, "release transaction and require separately trusted recovery; do not retry"}},
		{"record replacement reopen fails", publicationReopenFailed, enrollmentRecordPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=committed; record=absent or intended", false, "release transaction and require separately trusted recovery; do not retry"}},
		{"reopened bytes mismatch", publicationMismatch, enrollmentNonePhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "record=reopened but unproven", false, "release transaction and require separately trusted recovery; do not retry or use either snapshot"}},
		{"marker reopen mismatch", publicationMismatch, enrollmentMarkerPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=absent or present, unproven; record=absent", false, "release transaction and require separately trusted recovery; do not retry or use either snapshot"}},
		{"record reopen mismatch", publicationMismatch, enrollmentRecordPhase, publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "marker=committed; record=absent or present, unproven", false, "release transaction and require separately trusted recovery; do not retry or use either snapshot"}},
		{"exact reopen clock untrusted", publicationExactClock, enrollmentNonePhase, publicationOutcome{"CLOCK_UNTRUSTED", "record=intended", false, "retain commit; release transaction; later reload under trusted time; do not retry enrollment"}},
		{"exact reopen expired including equality", publicationExactExpired, enrollmentNonePhase, publicationOutcome{"EXPIRED", "record=intended", false, "retain commit; release transaction; later reload under current trusted time; do not retry enrollment"}},
		{"marker exact reopen expired at equality", publicationExactExpired, enrollmentMarkerPhase, publicationOutcome{"EXPIRED", "marker=intended; record=absent", false, "retain commit; release transaction; later reload under current trusted time; do not retry enrollment"}},
		{"record exact reopen clock untrusted", publicationExactClock, enrollmentRecordPhase, publicationOutcome{"CLOCK_UNTRUSTED", "marker=committed; record=intended", false, "retain commit; release transaction; later reload under trusted time; do not retry enrollment"}},
		{"exact reopen valid", publicationExactValid, enrollmentNonePhase, publicationOutcome{"SUCCESS", "record=intended", true, "return success and release transaction"}},
		{"marker pre-replace IO failure", publicationTempFailure, enrollmentMarkerPhase, publicationOutcome{"STATE_IO", "marker=absent; record=absent", false, "release transaction; do not replace"}},
		{"marker pre-replace identity change", publicationIdentityChange, enrollmentMarkerPhase, publicationOutcome{"STATE_CORRUPT", "marker=absent; record=absent", false, "release failed transaction; reload before any separately authorized attempt"}},
		{"record pre-replace IO failure", publicationTempFailure, enrollmentRecordPhase, publicationOutcome{"STATE_IO", "marker=committed; record=absent", false, "release transaction; do not replace"}},
		{"record pre-replace identity change", publicationIdentityChange, enrollmentRecordPhase, publicationOutcome{"STATE_CORRUPT", "marker=committed; record=absent", false, "release failed transaction; reload before any separately authorized attempt"}},
		{"marker exact publication", publicationExactValid, enrollmentMarkerPhase, publicationOutcome{"SUCCESS", "marker=intended; record=absent", false, "begin separate record publication from a fresh locked load; marker alone does not enroll"}},
		{"record exact publication", publicationExactValid, enrollmentRecordPhase, publicationOutcome{"SUCCESS", "marker=committed; record=intended", true, "return success and release transaction"}},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := classifyPublicationOutcome(tt.phase, tt.enrollment); got != tt.want {
				t.Fatalf("classifyPublicationOutcome() = %#v, want %#v", got, tt.want)
			}
		})
	}
}
