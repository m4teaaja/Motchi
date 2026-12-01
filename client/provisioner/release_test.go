package provisioner

import (
	"testing"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

func TestReleaseFailureMapsSignedAssignmentOutcomes(t *testing.T) {
	for _, tc := range []struct {
		name string
		err  error
		code ErrorCode
	}{
		{name: "malformed or missing companion is metadata invalid", err: policy.ErrInvalid, code: CodeMetadataInvalid},
		{name: "expired applicability", err: policy.ErrExpired, code: CodeMetadataExpired},
		{name: "rollback", err: policy.ErrRollback, code: CodeRollback},
		{name: "absent runtime target", err: tuf.ErrTarget, code: CodeNoTarget},
	} {
		t.Run(tc.name, func(t *testing.T) {
			got := releaseFailure(tc.err)
			if got.Code != tc.code || got.Stage != StageVerifyMetadata {
				t.Fatalf("release failure = code %d stage %d, want code %d stage %d", got.Code, got.Stage, tc.code, StageVerifyMetadata)
			}
		})
	}
}
