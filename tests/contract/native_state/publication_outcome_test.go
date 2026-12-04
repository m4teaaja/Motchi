package native_state

import "testing"

type publicationPhase string

const (
	publicationBeforeReplace  publicationPhase = "before-replacement"
	publicationReplaceFailed  publicationPhase = "replacement-reported-failure"
	publicationReopenFailed   publicationPhase = "reopen-failed"
	publicationReopenMismatch publicationPhase = "reopen-mismatch"
	publicationReopened       publicationPhase = "reopened"
)

type publicationOutcome struct {
	category      string
	authoritative string
	callerNext    string
}

type enrollmentPublication string

const (
	enrollmentNonePhase   enrollmentPublication = ""
	enrollmentMarkerPhase enrollmentPublication = "marker"
	enrollmentRecordPhase enrollmentPublication = "record"
)

func classifyPublicationOutcome(phase publicationPhase, identityChanged bool, effectiveUnix, expiryUnix int64, clockTrusted bool, enrollment enrollmentPublication) publicationOutcome {
	if phase == publicationBeforeReplace && enrollment == enrollmentRecordPhase {
		return publicationOutcome{"STATE_IO", "marker", "do not retry enrollment; ordinary startup returns STATE_MISSING"}
	}
	if phase == publicationBeforeReplace && enrollment == enrollmentMarkerPhase {
		return publicationOutcome{"STATE_IO", "none", "do not publish record; enrollment did not commit"}
	}
	switch {
	case phase == publicationBeforeReplace && identityChanged:
		return publicationOutcome{"STATE_CORRUPT", "old", "abort; release transaction and reload before any retry"}
	case phase == publicationBeforeReplace:
		return publicationOutcome{"STATE_IO", "old", "abort; release transaction and reload before any retry"}
	case phase == publicationReplaceFailed:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "old-or-intended", "do not offer or retry stale state; reconcile under lock"}
	case phase == publicationReopenFailed:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "intended-unconfirmed", "do not offer or retry; fail closed for trusted recovery"}
	case phase == publicationReopenMismatch || identityChanged:
		return publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "reopened-unproven", "do not offer or retry either snapshot; fail closed for trusted recovery"}
	case !clockTrusted:
		return publicationOutcome{"CLOCK_UNTRUSTED", "intended", "do not offer or activate; retain commit and reload under trusted time"}
	case effectiveUnix >= expiryUnix:
		return publicationOutcome{"EXPIRED", "intended", "do not offer or activate; retain commit and reload under current trusted time"}
	default:
		return publicationOutcome{"SUCCESS", "intended", "offer or activate only after all checks pass"}
	}
}

func TestPublicationOutcome(t *testing.T) {
	const expiry int64 = 1_798_718_400
	tests := []struct {
		name           string
		phase          publicationPhase
		identityChange bool
		effective      int64
		clockTrusted   bool
		enrollment     enrollmentPublication
		want           publicationOutcome
	}{
		{
			name:         "pre-replacement failure",
			phase:        publicationBeforeReplace,
			effective:    expiry - 10,
			clockTrusted: true,
			want:         publicationOutcome{"STATE_IO", "old", "abort; release transaction and reload before any retry"},
		},
		{
			name:           "pre-replacement identity change",
			phase:          publicationBeforeReplace,
			identityChange: true,
			effective:      expiry - 10,
			clockTrusted:   true,
			want:           publicationOutcome{"STATE_CORRUPT", "old", "abort; release transaction and reload before any retry"},
		},
		{
			name:         "replacement-reported failure",
			phase:        publicationReplaceFailed,
			effective:    expiry - 10,
			clockTrusted: true,
			want:         publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "old-or-intended", "do not offer or retry stale state; reconcile under lock"},
		},
		{
			name:         "replacement success with failed reopen",
			phase:        publicationReopenFailed,
			effective:    expiry - 10,
			clockTrusted: true,
			want:         publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "intended-unconfirmed", "do not offer or retry; fail closed for trusted recovery"},
		},
		{
			name:         "replacement success with mismatched reopen",
			phase:        publicationReopenMismatch,
			effective:    expiry - 10,
			clockTrusted: true,
			want:         publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "reopened-unproven", "do not offer or retry either snapshot; fail closed for trusted recovery"},
		},
		{
			name:           "replacement success with unexpected reopened identity",
			phase:          publicationReopened,
			identityChange: true,
			effective:      expiry - 10,
			clockTrusted:   true,
			want:           publicationOutcome{"STATE_DURABILITY_UNCERTAIN", "reopened-unproven", "do not offer or retry either snapshot; fail closed for trusted recovery"},
		},
		{
			name:         "expiry crossed after reopen",
			phase:        publicationReopened,
			effective:    expiry + 1,
			clockTrusted: true,
			want:         publicationOutcome{"EXPIRED", "intended", "do not offer or activate; retain commit and reload under current trusted time"},
		},
		{
			name:         "expiry equality after reopen",
			phase:        publicationReopened,
			effective:    expiry,
			clockTrusted: true,
			want:         publicationOutcome{"EXPIRED", "intended", "do not offer or activate; retain commit and reload under current trusted time"},
		},
		{
			name:         "clock untrusted after reopen",
			phase:        publicationReopened,
			effective:    expiry - 10,
			clockTrusted: false,
			want:         publicationOutcome{"CLOCK_UNTRUSTED", "intended", "do not offer or activate; retain commit and reload under trusted time"},
		},
		{
			name:         "exact reopen before expiry",
			phase:        publicationReopened,
			effective:    expiry - 1,
			clockTrusted: true,
			want:         publicationOutcome{"SUCCESS", "intended", "offer or activate only after all checks pass"},
		},
		{
			name:         "enrollment marker fails before replacement",
			phase:        publicationBeforeReplace,
			effective:    expiry - 1,
			clockTrusted: true,
			enrollment:   enrollmentMarkerPhase,
			want:         publicationOutcome{"STATE_IO", "none", "do not publish record; enrollment did not commit"},
		},
		{
			name:         "enrollment record fails before replacement",
			phase:        publicationBeforeReplace,
			effective:    expiry - 1,
			clockTrusted: true,
			enrollment:   enrollmentRecordPhase,
			want:         publicationOutcome{"STATE_IO", "marker", "do not retry enrollment; ordinary startup returns STATE_MISSING"},
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := classifyPublicationOutcome(tt.phase, tt.identityChange, tt.effective, expiry, tt.clockTrusted, tt.enrollment); got != tt.want {
				t.Fatalf("classifyPublicationOutcome() = %#v, want %#v", got, tt.want)
			}
		})
	}
}
