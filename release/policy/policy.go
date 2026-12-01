// Package releasepolicy enforces Motchi's signed target and monotonic release
// state rules after a TUF provider has authenticated metadata. It deliberately
// does not parse or verify TUF metadata itself.
package releasepolicy

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"regexp"
	"strings"
	"time"
)

const (
	MaxTargetCustomBytes     = 4096
	MaxAssignmentCustomBytes = 4096
	MaxAssignmentBytes       = 8192
	MaxArtifactBytes         = 128 * 1024 * 1024
	MaxOrdinal               = 1<<53 - 1
	MaxRoleVersion           = 1<<53 - 1
)

var (
	ErrInvalid          = errors.New("invalid release policy input")
	ErrRollback         = errors.New("release state rollback")
	ErrClock            = errors.New("release clock outside accepted window")
	ErrStateCorrupt     = errors.New("release state is corrupt")
	ErrStateExists      = errors.New("release state already exists")
	ErrStateMissing     = errors.New("release state missing")
	semverPattern       = regexp.MustCompile(`^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$`)
	commitPattern       = regexp.MustCompile(`^[0-9a-f]{40}$`)
	targetSuffixPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9.-]{0,95}$`)
	hexDigestPattern    = regexp.MustCompile(`^[0-9a-f]{64}$`)
)

type Environment string
type Channel string

const (
	Local      Environment = "local"
	Test       Environment = "test"
	Staging    Environment = "staging"
	Production Environment = "production"
	Stable     Channel     = "stable"
	Beta       Channel     = "beta"
	Dev        Channel     = "dev"
)

type RuntimeABI struct {
	Major    int `json:"major"`
	MinMinor int `json:"minMinor"`
	MaxMinor int `json:"maxMinor"`
}

type Compatibility struct {
	MinOSBuild int `json:"minOsBuild"`
}

// TargetCustom is the frozen contracts/compatibility/target-custom-v1 schema.
type TargetCustom struct {
	Schema         int           `json:"schema"`
	Environment    Environment   `json:"environment"`
	Product        string        `json:"product"`
	ArtifactKind   string        `json:"artifactKind"`
	DisplayVersion string        `json:"displayVersion"`
	Platform       string        `json:"platform"`
	RuntimeABI     RuntimeABI    `json:"runtimeAbi"`
	Profiles       []string      `json:"profiles"`
	Compatibility  Compatibility `json:"compatibility"`
	Channel        Channel       `json:"channel"`
	Promotion      int64         `json:"promotionOrdinal"`
	SourceCommit   string        `json:"sourceCommit"`
}

type TargetIdentity struct {
	Name   string `json:"name"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

// AssignmentTargetIdentity identifies the immutable assignment companion in
// the authenticated channel role. Its name includes the channel path.
type AssignmentTargetIdentity struct {
	Name   string `json:"name"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

type SignedRole struct {
	Role    Channel `json:"role"`
	Version int64   `json:"version"`
}

// AssignmentTargetCustom is the signed custom.motchi object for an
// assignment-companion target. It is separate from the frozen runtime
// TargetCustom V1 schema.
type AssignmentTargetCustom struct {
	Schema                 int                      `json:"schema"`
	Kind                   string                   `json:"kind"`
	Environment            Environment              `json:"environment"`
	Channel                Channel                  `json:"channel"`
	AssignmentTarget       AssignmentTargetIdentity `json:"assignmentTarget"`
	Target                 TargetIdentity           `json:"target"`
	PromotionOrdinal       int64                    `json:"promotionOrdinal"`
	SourceCommit           string                   `json:"sourceCommit"`
	EvidenceSHA256         string                   `json:"evidenceSha256"`
	SignedRole             SignedRole               `json:"signedRole"`
	ApplicabilityExpiresAt string                   `json:"applicabilityExpiresAt"`
}

// Applicability is an authenticated, typed proof derived only from a
// terminating TUF channel role and its exact runtime/assignment target pair.
type Applicability struct {
	AssignmentTarget AssignmentTargetIdentity
	Target           TargetIdentity
	Environment      Environment
	Channel          Channel
	Promotion        int64
	SourceCommit     string
	EvidenceSHA256   string
	ChannelRole      MetadataIdentity
	Expires          time.Time
}

type Host struct {
	Environment Environment
	Channel     Channel
	Profile     string
	OSBuild     int
	ABIMajor    int
	ABIMinor    int
}

// ValidateTarget validates signed custom fields and their binding to TUF's
// authenticated target length/hash. The caller must obtain name/length/hash
// only from authenticated, correctly delegated TUF metadata.
func ValidateTarget(raw []byte, identity TargetIdentity, host Host) (TargetCustom, error) {
	var c TargetCustom
	if len(raw) > MaxTargetCustomBytes || !decodeStrict(raw, &c, 4) ||
		!c.valid() || !targetIdentityValid(identity) || c.Environment != host.Environment ||
		c.Channel != host.Channel || c.Profiles[0] != host.Profile ||
		host.OSBuild < c.Compatibility.MinOSBuild || host.ABIMajor != c.RuntimeABI.Major ||
		host.ABIMinor < c.RuntimeABI.MinMinor {
		return TargetCustom{}, ErrInvalid
	}
	return c, nil
}

// ValidateAssignmentCustom validates the signed custom for an assignment
// companion after the TUF channel role and both target descriptors have been
// authenticated. Assignment body and evidence bytes remain service-side
// bindings; this verifier only receives their signed descriptor identities.
func ValidateAssignmentCustom(raw []byte, assignment AssignmentTargetIdentity, target TargetIdentity,
	custom TargetCustom, role MetadataIdentity, host Host) (Applicability, error) {
	var wrapped struct {
		Motchi AssignmentTargetCustom `json:"motchi"`
	}
	if len(raw) > MaxAssignmentCustomBytes || !decodeStrict(raw, &wrapped, 6) {
		return Applicability{}, ErrInvalid
	}
	d := wrapped.Motchi
	expires, err := parseApplicabilityTime(d.ApplicabilityExpiresAt)
	if err != nil || d.Schema != 1 || d.Kind != "channel-assignment-descriptor" ||
		!validEnvironment(d.Environment) || d.Environment != host.Environment ||
		!validChannel(d.Channel) || d.Channel != host.Channel ||
		!validAssignmentTarget(d.AssignmentTarget, d.Channel, target) || d.AssignmentTarget != assignment ||
		!targetIdentityValid(d.Target) || d.Target != target ||
		d.PromotionOrdinal != custom.Promotion || d.SourceCommit != custom.SourceCommit ||
		d.Environment != custom.Environment || d.Channel != custom.Channel ||
		!hexDigestPattern.MatchString(d.EvidenceSHA256) ||
		d.SignedRole.Role != d.Channel || d.SignedRole.Version < 1 ||
		d.SignedRole.Version != role.Version || !role.Valid(MaxTargetsBytes) {
		return Applicability{}, ErrInvalid
	}
	return Applicability{AssignmentTarget: assignment, Target: target, Environment: d.Environment,
		Channel: d.Channel, Promotion: d.PromotionOrdinal, SourceCommit: d.SourceCommit,
		EvidenceSHA256: d.EvidenceSHA256, ChannelRole: role, Expires: expires}, nil
}

func validAssignmentTarget(assignment AssignmentTargetIdentity, channel Channel, target TargetIdentity) bool {
	return assignment.Name == string(channel)+"/"+target.Name+".assignment.json" &&
		hexDigestPattern.MatchString(assignment.SHA256) &&
		assignment.Length >= 1 && assignment.Length <= MaxAssignmentBytes
}

func parseApplicabilityTime(value string) (time.Time, error) {
	const layout = "2006-01-02T15:04:05Z"
	t, err := time.Parse(layout, value)
	if err != nil || t.Year() < 1 || t.UTC().Format(layout) != value {
		return time.Time{}, ErrInvalid
	}
	return t.UTC(), nil
}

func validApplicabilityTime(value string) bool {
	_, err := parseApplicabilityTime(value)
	return err == nil
}

func (c TargetCustom) valid() bool {
	// V1 defines a single profile and requires distinct profile IDs.
	return c.Schema == 1 && validEnvironment(c.Environment) && c.Product == "motchi" &&
		c.ArtifactKind == "standalone-runtime-exe" && c.Platform == "windows-x64" &&
		len(c.DisplayVersion) <= 64 && semverPattern.MatchString(c.DisplayVersion) &&
		c.RuntimeABI.Major == 1 && c.RuntimeABI.MinMinor >= 0 && c.RuntimeABI.MaxMinor <= 65535 &&
		c.RuntimeABI.MinMinor <= c.RuntimeABI.MaxMinor &&
		len(c.Profiles) == 1 && c.Profiles[0] == "standalone-dev-windows-x64" &&
		c.Compatibility.MinOSBuild >= 22000 && c.Compatibility.MinOSBuild <= 99999 &&
		validChannel(c.Channel) && validOrdinal(c.Promotion) && commitPattern.MatchString(c.SourceCommit)
}

func targetIdentityValid(t TargetIdentity) bool {
	suffix, found := strings.CutPrefix(t.Name, t.SHA256+".")
	return found && hexDigestPattern.MatchString(t.SHA256) && targetSuffixPattern.MatchString(suffix) &&
		!strings.HasSuffix(suffix, ".") && t.Length >= 1 && t.Length <= MaxArtifactBytes
}

func validEnvironment(e Environment) bool {
	return e == Local || e == Test || e == Staging || e == Production
}

func validChannel(c Channel) bool { return c == Stable || c == Beta || c == Dev }

func validOrdinal(n int64) bool { return n >= 1 && n <= MaxOrdinal }

// Digest returns the lowercase SHA-256 of exact bytes.
func Digest(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}
