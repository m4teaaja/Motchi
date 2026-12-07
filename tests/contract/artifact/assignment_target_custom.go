package artifact

import (
	"crypto/sha256"
	"encoding/hex"
	"regexp"
	"strings"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var (
	assignmentTargetNameRE = regexp.MustCompile(`^(stable|beta|dev)/[0-9a-f]{64}\.[a-z0-9][a-z0-9.-]{0,95}\.assignment\.json$`)
	applicabilityTimeRE    = regexp.MustCompile(`^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$`)
)

// TargetIdentity is the exact TUF target name, SHA-256, and byte length from an authenticated role.
type TargetIdentity struct {
	Name   string
	SHA256 string
	Length int64
}

// AssignmentTargetContext contains only independently authenticated facts available to the verifier.
// VerifiedTUFExpiry is the earliest expiry across the enrolled root, timestamp, snapshot, top-level
// targets, and delegated channel metadata. Runtime* comes from the signed runtime custom plus its TUF
// target entry. AssignmentTarget comes from the exact entry in the authenticated delegated role.
// AssignmentBytes is optional and is supplied only for provider-side body correlation.
type AssignmentTargetContext struct {
	TrustedNow, VerifiedTUFExpiry time.Time
	Environment, Channel          string
	RuntimeTarget                 TargetIdentity
	RuntimePromotionOrdinal       int64
	RuntimeSourceCommit           string
	VerifiedEvidenceSHA256        string
	ChannelRoleName               string
	ChannelRoleVersion            int64
	AssignmentTarget              TargetIdentity
	AssignmentBytes               []byte
}

// AssignmentTargetCustom is a strictly decoded companion target custom object.
type AssignmentTargetCustom struct {
	Environment, Channel         string
	AssignmentTarget, Target     TargetIdentity
	PromotionOrdinal             int64
	SourceCommit, EvidenceSHA256 string
	SignedRoleName               string
	SignedRoleVersion            int64
	ApplicabilityExpiresAt       time.Time
}

// ValidateAssignmentTargetCustom validates the additive assignment-companion custom schema and its
// joins to the current delegated role, runtime target and authenticated facts. The caller must first
// verify the complete TUF chain and derive ctx only from that verified result. When AssignmentBytes is
// present, it also checks the provider-side exact body and evidence bindings. It returns the effective
// expiry: min(assignment applicability expiry, earliest verified TUF expiry).
func ValidateAssignmentTargetCustom(raw []byte, ctx AssignmentTargetContext) (*AssignmentTargetCustom, time.Time, error) {
	v, err := strictjson.Parse(raw, 4096, 6)
	if err != nil {
		return nil, time.Time{}, err
	}
	root, err := strictjson.Object(v, "custom", []string{"motchi"})
	if err != nil {
		return nil, time.Time{}, err
	}
	m, err := strictjson.Object(root["motchi"], "custom.motchi", []string{"schema", "kind", "environment", "channel",
		"assignmentTarget", "target", "promotionOrdinal", "sourceCommit", "evidenceSha256", "signedRole", "applicabilityExpiresAt"})
	if err != nil {
		return nil, time.Time{}, err
	}
	if _, err := strictjson.Int(m["schema"], "schema", 1, 1); err != nil {
		return nil, time.Time{}, err
	}
	if _, err := strictjson.Enum(m["kind"], "kind", []string{"channel-assignment-descriptor"}); err != nil {
		return nil, time.Time{}, err
	}
	c := &AssignmentTargetCustom{}
	if c.Environment, err = strictjson.Enum(m["environment"], "environment", []string{"local", "test", "staging", "production"}); err != nil {
		return nil, time.Time{}, err
	}
	if c.Channel, err = strictjson.Enum(m["channel"], "channel", []string{"stable", "beta", "dev"}); err != nil {
		return nil, time.Time{}, err
	}
	if c.AssignmentTarget, err = parseTargetIdentity(m["assignmentTarget"], "assignmentTarget", assignmentTargetNameRE, 8192, false); err != nil {
		return nil, time.Time{}, err
	}
	if c.Target, err = parseTargetIdentity(m["target"], "target", targetRE, 134217728, true); err != nil {
		return nil, time.Time{}, err
	}
	if c.PromotionOrdinal, err = strictjson.Int(m["promotionOrdinal"], "promotionOrdinal", 1, maxSafeInt); err != nil {
		return nil, time.Time{}, err
	}
	if c.SourceCommit, err = strictjson.String(m["sourceCommit"], "sourceCommit", hex40RE, 40); err != nil {
		return nil, time.Time{}, err
	}
	if c.EvidenceSHA256, err = strictjson.String(m["evidenceSha256"], "evidenceSha256", hex64RE, 64); err != nil {
		return nil, time.Time{}, err
	}
	role, err := strictjson.Object(m["signedRole"], "signedRole", []string{"role", "version"})
	if err != nil {
		return nil, time.Time{}, err
	}
	if c.SignedRoleName, err = strictjson.Enum(role["role"], "signedRole.role", []string{"stable", "beta", "dev"}); err != nil {
		return nil, time.Time{}, err
	}
	if c.SignedRoleVersion, err = strictjson.Int(role["version"], "signedRole.version", 1, maxSafeInt); err != nil {
		return nil, time.Time{}, err
	}
	expires, err := strictjson.String(m["applicabilityExpiresAt"], "applicabilityExpiresAt", applicabilityTimeRE, 20)
	if err != nil {
		return nil, time.Time{}, err
	}
	c.ApplicabilityExpiresAt, err = time.Parse("2006-01-02T15:04:05Z", expires)
	if err != nil || c.ApplicabilityExpiresAt.UTC().Format("2006-01-02T15:04:05Z") != expires {
		return nil, time.Time{}, strictjson.Fail("invalid_value", "applicabilityExpiresAt is not canonical UTC whole-second time")
	}
	if err := bindAssignmentDescriptor(c, ctx); err != nil {
		return nil, time.Time{}, err
	}
	if ctx.TrustedNow.IsZero() || ctx.VerifiedTUFExpiry.IsZero() {
		return nil, time.Time{}, strictjson.Fail("invalid_value", "trusted time and verified TUF expiry are required")
	}
	if !ctx.TrustedNow.Before(ctx.VerifiedTUFExpiry) || !ctx.TrustedNow.Before(c.ApplicabilityExpiresAt) {
		return nil, time.Time{}, strictjson.Fail("expired", "assignment or verified TUF metadata expired at trusted time")
	}
	effective := ctx.VerifiedTUFExpiry
	if c.ApplicabilityExpiresAt.Before(effective) {
		effective = c.ApplicabilityExpiresAt
	}
	return c, effective, nil
}

func parseTargetIdentity(v any, where string, nameRE *regexp.Regexp, maxLength int64, requireDigestPrefix bool) (TargetIdentity, error) {
	m, err := strictjson.Object(v, where, []string{"name", "sha256", "length"})
	if err != nil {
		return TargetIdentity{}, err
	}
	var out TargetIdentity
	if out.Name, err = strictjson.String(m["name"], where+".name", nameRE, 192); err != nil {
		return TargetIdentity{}, err
	}
	if out.SHA256, err = strictjson.String(m["sha256"], where+".sha256", hex64RE, 64); err != nil {
		return TargetIdentity{}, err
	}
	if requireDigestPrefix && !strings.HasPrefix(out.Name, out.SHA256+".") {
		return TargetIdentity{}, strictjson.Fail("invalid_value", "%s name does not carry its SHA-256", where)
	}
	if out.Length, err = strictjson.Int(m["length"], where+".length", 1, maxLength); err != nil {
		return TargetIdentity{}, err
	}
	return out, nil
}

func bindAssignmentDescriptor(c *AssignmentTargetCustom, ctx AssignmentTargetContext) error {
	if c.Environment != ctx.Environment || c.Channel != ctx.Channel || c.Channel != ctx.ChannelRoleName ||
		ctx.ChannelRoleVersion < 1 || c.SignedRoleName != c.Channel || c.SignedRoleVersion != ctx.ChannelRoleVersion {
		return strictjson.Fail("invalid_value", "descriptor environment, channel, or signed role differs from authenticated role facts")
	}
	if c.PromotionOrdinal != ctx.RuntimePromotionOrdinal || c.SourceCommit != ctx.RuntimeSourceCommit {
		return strictjson.Fail("invalid_value", "descriptor promotion identity differs from signed runtime custom")
	}
	if ctx.RuntimeTarget.Name == "" || ctx.RuntimeTarget.SHA256 == "" || ctx.RuntimeTarget.Length < 1 || c.Target != ctx.RuntimeTarget {
		return strictjson.Fail("invalid_value", "descriptor runtime identity differs from authenticated runtime target")
	}
	if ctx.AssignmentTarget.Length < 1 || !hex64RE.MatchString(ctx.AssignmentTarget.SHA256) {
		return strictjson.Fail("invalid_value", "authenticated delegated role has no valid assignment target descriptor")
	}
	wantAssignmentPath := ctx.Channel + "/" + ctx.RuntimeTarget.Name + ".assignment.json"
	if c.AssignmentTarget.Name != wantAssignmentPath || ctx.AssignmentTarget.Name != wantAssignmentPath ||
		c.AssignmentTarget != ctx.AssignmentTarget {
		return strictjson.Fail("invalid_value", "assignment descriptor differs from the exact delegated TUF target entry")
	}
	if ctx.VerifiedEvidenceSHA256 != "" && (!hex64RE.MatchString(ctx.VerifiedEvidenceSHA256) || c.EvidenceSHA256 != ctx.VerifiedEvidenceSHA256) {
		return strictjson.Fail("invalid_value", "descriptor evidence digest differs from exact verified evidence")
	}
	// S05/S06 consume only the signed descriptor and the authenticated TUF target descriptor above;
	// they do not fetch the assignment companion body. The provider passes AssignmentBytes during
	// activation to correlate the signed descriptor to the exact body bytes and authenticated evidence.
	if ctx.AssignmentBytes == nil {
		return nil
	}
	if ctx.AssignmentTarget.Length != int64(len(ctx.AssignmentBytes)) || ctx.AssignmentTarget.SHA256 != digestBytes(ctx.AssignmentBytes) {
		return strictjson.Fail("invalid_value", "assignment target descriptor does not match exact companion bytes")
	}
	if err := ValidateAssignment(ctx.AssignmentBytes); err != nil {
		return strictjson.Fail("invalid_value", "exact assignment companion is invalid: %v", err)
	}
	v, err := strictjson.Parse(ctx.AssignmentBytes, 8192, 4)
	if err != nil {
		return err
	}
	assignment := v.(map[string]any)
	assignmentTarget, err := parseTargetIdentity(assignment["target"], "assignment.target", targetRE, 134217728, true)
	if err != nil {
		return err
	}
	assignmentRole := assignment["signedRole"].(map[string]any)
	assignmentRoleName, err := strictjson.Enum(assignmentRole["role"], "assignment.signedRole.role", []string{"stable", "beta", "dev"})
	if err != nil {
		return err
	}
	assignmentRoleVersion, err := strictjson.Int(assignmentRole["version"], "assignment.signedRole.version", 1, maxSafeInt)
	if err != nil {
		return err
	}
	assignmentChannel, _ := strictjson.Enum(assignment["channel"], "assignment.channel", []string{"stable", "beta", "dev"})
	assignmentEnvironment, _ := strictjson.Enum(assignment["environment"], "assignment.environment", []string{"local", "test", "staging", "production"})
	assignmentOrdinal, _ := strictjson.Int(assignment["promotionOrdinal"], "assignment.promotionOrdinal", 1, maxSafeInt)
	assignmentCommit, _ := strictjson.String(assignment["sourceCommit"], "assignment.sourceCommit", hex40RE, 40)
	assignmentEvidence, _ := strictjson.String(assignment["evidenceSha256"], "assignment.evidenceSha256", hex64RE, 64)
	if assignmentTarget != ctx.RuntimeTarget || c.Target != assignmentTarget || assignmentChannel != c.Channel ||
		assignmentEnvironment != c.Environment || assignmentOrdinal != c.PromotionOrdinal || assignmentCommit != c.SourceCommit ||
		assignmentEvidence != c.EvidenceSHA256 ||
		(ctx.VerifiedEvidenceSHA256 != "" && assignmentEvidence != ctx.VerifiedEvidenceSHA256) ||
		assignmentRoleName != c.SignedRoleName || assignmentRoleVersion != c.SignedRoleVersion {
		return strictjson.Fail("invalid_value", "descriptor differs from exact assignment, runtime target, evidence, or role")
	}
	return nil
}
func digestBytes(raw []byte) string {
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:])
}

// AssignmentFloor is the persisted channel-floor identity needed to decide whether a refresh may
// retain a promotion ordinal. It contains no upstream freshness-role versions: those may advance if
// the authenticated channel role and exact assignment companion remain unchanged.
type AssignmentFloor struct {
	PromotionOrdinal       int64
	AssignmentSHA256       string
	ApplicabilityExpiresAt time.Time
	ChannelRoleVersion     int64
}

// CheckAssignmentRenewal allows same-ordinal freshness-only renewal only when the exact companion,
// expiry, and delegated role version remain identical. A changed assignment requires a higher
// ordinal and a newer delegated channel-role version. Extending applicability always changes the
// exact companion and therefore requires a higher ordinal.
func CheckAssignmentRenewal(previous, candidate AssignmentFloor) error {
	if previous.PromotionOrdinal < 1 || candidate.PromotionOrdinal < 1 ||
		previous.ChannelRoleVersion < 1 || candidate.ChannelRoleVersion < 1 ||
		!hex64RE.MatchString(previous.AssignmentSHA256) ||
		!hex64RE.MatchString(candidate.AssignmentSHA256) ||
		previous.ApplicabilityExpiresAt.IsZero() || candidate.ApplicabilityExpiresAt.IsZero() {
		return strictjson.Fail("invalid_value", "assignment floor is incomplete")
	}
	if candidate.PromotionOrdinal < previous.PromotionOrdinal {
		return strictjson.Fail("invalid_value", "promotion ordinal rollback")
	}
	if candidate.PromotionOrdinal == previous.PromotionOrdinal {
		if candidate.AssignmentSHA256 != previous.AssignmentSHA256 ||
			!candidate.ApplicabilityExpiresAt.Equal(previous.ApplicabilityExpiresAt) ||
			candidate.ChannelRoleVersion != previous.ChannelRoleVersion {
			return strictjson.Fail("invalid_value", "same ordinal changed assignment bytes, applicability expiry, or delegated role version")
		}
		return nil
	}
	if candidate.ChannelRoleVersion <= previous.ChannelRoleVersion {
		return strictjson.Fail("invalid_value", "higher promotion ordinal requires a newer delegated channel role version")
	}
	if candidate.AssignmentSHA256 == previous.AssignmentSHA256 {
		return strictjson.Fail("invalid_value", "higher promotion ordinal requires a new exact assignment companion")
	}
	return nil
}
