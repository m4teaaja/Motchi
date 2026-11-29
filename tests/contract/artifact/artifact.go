// Package artifact is the test-only reference validator for contracts/artifact: CI/candidate evidence
// records and channel assignment records (traceability source commit -> optional tag -> digest -> CI
// evidence -> later signed channel assignment, RELEASE_WORKFLOW.md).
package artifact

import (
	"regexp"
	"strings"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var (
	hex40RE   = regexp.MustCompile(`^[0-9a-f]{40}$`)
	hex64RE   = regexp.MustCompile(`^[0-9a-f]{64}$`)
	refRE     = regexp.MustCompile(`^refs/(heads|pull|tags)/[A-Za-z0-9._/-]{1,180}$`)
	tagRE     = regexp.MustCompile(`^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$`)
	nameRE    = regexp.MustCompile(`^[A-Za-z0-9._-]{1,128}$`)
	checkRE   = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,62}$`)
	qRE       = regexp.MustCompile(`^Q(0[1-9]|1[0-6])$`)
	targetRE  = regexp.MustCompile(`^[0-9a-f]{64}\.[a-z0-9][a-z0-9.-]{0,95}$`)
	approvRE  = regexp.MustCompile(`^[A-Za-z0-9._:/#-]{1,128}$`)
	anyTextRE = regexp.MustCompile(`^[^\x00-\x1f]+$`)
)

const maxSafeInt = 9007199254740991

// ValidateEvidence applies evidence-v1.schema.json and its cross-field rules.
func ValidateEvidence(raw []byte) error {
	v, err := strictjson.Parse(raw, 65536, 6)
	if err != nil {
		return err
	}
	m, err := strictjson.Object(v, "evidence", []string{"schema", "kind", "source", "build", "artifacts", "ci", "tests", "channelAssignment"})
	if err != nil {
		return err
	}
	if _, err := strictjson.Int(m["schema"], "schema", 1, 1); err != nil {
		return err
	}
	if _, err := strictjson.Enum(m["kind"], "kind", []string{"ci-evidence"}); err != nil {
		return err
	}
	src, err := strictjson.Object(m["source"], "source", []string{"repository", "commit", "ref", "tag"})
	if err != nil {
		return err
	}
	if _, err := strictjson.Enum(src["repository"], "source.repository", []string{"m4teaaja/Motchi"}); err != nil {
		return err
	}
	if _, err := strictjson.String(src["commit"], "source.commit", hex40RE, 40); err != nil {
		return err
	}
	if _, err := strictjson.String(src["ref"], "source.ref", refRE, 200); err != nil {
		return err
	}
	if src["tag"] != nil {
		tag, err := strictjson.Object(src["tag"], "source.tag", []string{"name", "object"})
		if err != nil {
			return err
		}
		if _, err := strictjson.String(tag["name"], "source.tag.name", tagRE, 65); err != nil {
			return err
		}
		if _, err := strictjson.String(tag["object"], "source.tag.object", hex40RE, 40); err != nil {
			return err
		}
	}
	build, err := strictjson.Object(m["build"], "build", []string{"toolchainLockSha256", "matchesLock", "invocations"})
	if err != nil {
		return err
	}
	if _, err := strictjson.String(build["toolchainLockSha256"], "build.toolchainLockSha256", hex64RE, 64); err != nil {
		return err
	}
	if _, ok := build["matchesLock"].(bool); !ok {
		return strictjson.Fail("wrong_type", "build.matchesLock")
	}
	inv, err := strictjson.Array(build["invocations"], "build.invocations", 1, 16)
	if err != nil {
		return err
	}
	for _, s := range inv {
		if _, err := strictjson.String(s, "build.invocations[]", anyTextRE, 256); err != nil {
			return err
		}
	}
	arts, err := strictjson.Array(m["artifacts"], "artifacts", 0, 64)
	if err != nil {
		return err
	}
	digests := map[string]bool{}
	for _, a := range arts {
		am, err := strictjson.Object(a, "artifacts[]", []string{"name", "kind", "platform", "sha256", "length"})
		if err != nil {
			return err
		}
		if _, err := strictjson.String(am["name"], "artifacts[].name", nameRE, 128); err != nil {
			return err
		}
		if _, err := strictjson.Enum(am["kind"], "artifacts[].kind", []string{"standalone-runtime-exe", "test-report", "toolchain-identity"}); err != nil {
			return err
		}
		if _, err := strictjson.Enum(am["platform"], "artifacts[].platform", []string{"windows-x64", "linux-x64", "any"}); err != nil {
			return err
		}
		d, err := strictjson.String(am["sha256"], "artifacts[].sha256", hex64RE, 64)
		if err != nil {
			return err
		}
		if _, err := strictjson.Int(am["length"], "artifacts[].length", 0, maxSafeInt); err != nil {
			return err
		}
		digests[d] = true
	}
	ci, err := strictjson.Object(m["ci"], "ci", []string{"provider", "workflow", "runId", "runAttempt", "event", "checks", "gate"})
	if err != nil {
		return err
	}
	if _, err := strictjson.Enum(ci["provider"], "ci.provider", []string{"github-actions"}); err != nil {
		return err
	}
	if _, err := strictjson.Enum(ci["workflow"], "ci.workflow", []string{".github/workflows/ci.yml"}); err != nil {
		return err
	}
	if _, err := strictjson.Int(ci["runId"], "ci.runId", 1, maxSafeInt); err != nil {
		return err
	}
	if _, err := strictjson.Int(ci["runAttempt"], "ci.runAttempt", 1, 1000); err != nil {
		return err
	}
	if _, err := strictjson.Enum(ci["event"], "ci.event", []string{"pull_request", "push", "workflow_dispatch"}); err != nil {
		return err
	}
	checks, err := strictjson.Array(ci["checks"], "ci.checks", 1, 32)
	if err != nil {
		return err
	}
	allGreen := true
	names := map[string]bool{}
	for _, c := range checks {
		cm, err := strictjson.Object(c, "ci.checks[]", []string{"name", "conclusion"})
		if err != nil {
			return err
		}
		n, err := strictjson.String(cm["name"], "ci.checks[].name", checkRE, 63)
		if err != nil {
			return err
		}
		if names[n] {
			return strictjson.Fail("invalid_value", "duplicate check %s", n)
		}
		names[n] = true
		conc, err := strictjson.Enum(cm["conclusion"], "ci.checks[].conclusion", []string{"success", "failure", "cancelled", "skipped"})
		if err != nil {
			return err
		}
		allGreen = allGreen && conc == "success"
	}
	gate, err := strictjson.Object(ci["gate"], "ci.gate", []string{"name", "conclusion"})
	if err != nil {
		return err
	}
	if _, err := strictjson.Enum(gate["name"], "ci.gate.name", []string{"ci-gate"}); err != nil {
		return err
	}
	gc, err := strictjson.Enum(gate["conclusion"], "ci.gate.conclusion", []string{"success", "failure"})
	if err != nil {
		return err
	}
	if (gc == "success") != allGreen {
		return strictjson.Fail("invalid_value", "gate %s inconsistent with checks (all success: %v)", gc, allGreen)
	}
	tests, err := strictjson.Array(m["tests"], "tests", 0, 64)
	if err != nil {
		return err
	}
	for _, tv := range tests {
		tm, err := strictjson.Object(tv, "tests[]", []string{"id", "scope", "result", "artifactSha256", "evidence"})
		if err != nil {
			return err
		}
		if _, err := strictjson.String(tm["id"], "tests[].id", qRE, 3); err != nil {
			return err
		}
		if _, err := strictjson.String(tm["scope"], "tests[].scope", anyTextRE, 200); err != nil {
			return err
		}
		if _, err := strictjson.Enum(tm["result"], "tests[].result", []string{"PASS", "FAIL", "BLOCKED", "NOT_RUN"}); err != nil {
			return err
		}
		if _, err := strictjson.String(tm["evidence"], "tests[].evidence", anyTextRE, 200); err != nil {
			return err
		}
		if tm["artifactSha256"] != nil {
			d, err := strictjson.String(tm["artifactSha256"], "tests[].artifactSha256", hex64RE, 64)
			if err != nil {
				return err
			}
			if !digests[d] {
				return strictjson.Fail("invalid_value", "test bound to an artifact not in this record")
			}
		}
	}
	if m["channelAssignment"] != nil {
		return strictjson.Fail("invalid_value", "CI evidence never carries a channel assignment")
	}
	return nil
}

// ValidateAssignment applies channel-assignment-v1.schema.json and its approval rules.
func ValidateAssignment(raw []byte) error {
	v, err := strictjson.Parse(raw, 8192, 4)
	if err != nil {
		return err
	}
	m, err := strictjson.Object(v, "assignment", []string{"schema", "kind", "environment", "channel", "target",
		"promotionOrdinal", "sourceCommit", "tag", "evidenceSha256", "approvals", "signedRole"})
	if err != nil {
		return err
	}
	if _, err := strictjson.Int(m["schema"], "schema", 1, 1); err != nil {
		return err
	}
	if _, err := strictjson.Enum(m["kind"], "kind", []string{"channel-assignment"}); err != nil {
		return err
	}
	if _, err := strictjson.Enum(m["environment"], "environment", []string{"local", "test", "staging", "production"}); err != nil {
		return err
	}
	channel, err := strictjson.Enum(m["channel"], "channel", []string{"stable", "beta", "dev"})
	if err != nil {
		return err
	}
	tgt, err := strictjson.Object(m["target"], "target", []string{"name", "sha256", "length"})
	if err != nil {
		return err
	}
	name, err := strictjson.String(tgt["name"], "target.name", targetRE, 161)
	if err != nil {
		return err
	}
	digest, err := strictjson.String(tgt["sha256"], "target.sha256", hex64RE, 64)
	if err != nil {
		return err
	}
	if !strings.HasPrefix(name, digest+".") {
		return strictjson.Fail("invalid_value", "target name does not carry its digest")
	}
	if _, err := strictjson.Int(tgt["length"], "target.length", 1, 134217728); err != nil {
		return err
	}
	if _, err := strictjson.Int(m["promotionOrdinal"], "promotionOrdinal", 1, maxSafeInt); err != nil {
		return err
	}
	if _, err := strictjson.String(m["sourceCommit"], "sourceCommit", hex40RE, 40); err != nil {
		return err
	}
	if m["tag"] != nil {
		if _, err := strictjson.String(m["tag"], "tag", tagRE, 65); err != nil {
			return err
		}
	}
	if _, err := strictjson.String(m["evidenceSha256"], "evidenceSha256", hex64RE, 64); err != nil {
		return err
	}
	approvals, err := strictjson.Array(m["approvals"], "approvals", 1, 8)
	if err != nil {
		return err
	}
	owner, automation := false, false
	for _, a := range approvals {
		am, err := strictjson.Object(a, "approvals[]", []string{"role", "reference"})
		if err != nil {
			return err
		}
		role, err := strictjson.Enum(am["role"], "approvals[].role", []string{"owner", "release-operator", "automation-dev"})
		if err != nil {
			return err
		}
		if _, err := strictjson.String(am["reference"], "approvals[].reference", approvRE, 128); err != nil {
			return err
		}
		owner = owner || role == "owner"
		automation = automation || role == "automation-dev"
	}
	if channel != "dev" && (!owner || automation) {
		return strictjson.Fail("invalid_value", "%s requires owner approval and no automation approval", channel)
	}
	sr, err := strictjson.Object(m["signedRole"], "signedRole", []string{"role", "version"})
	if err != nil {
		return err
	}
	role, err := strictjson.Enum(sr["role"], "signedRole.role", []string{"stable", "beta", "dev"})
	if err != nil {
		return err
	}
	if role != channel {
		return strictjson.Fail("invalid_value", "signed role %s differs from channel %s", role, channel)
	}
	_, err = strictjson.Int(sr["version"], "signedRole.version", 1, maxSafeInt)
	return err
}
