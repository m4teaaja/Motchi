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
)

const (
	MaxTargetCustomBytes = 4096
	MaxArtifactBytes     = 128 * 1024 * 1024
	MaxOrdinal           = 1<<53 - 1
	MaxRoleVersion       = 1<<53 - 1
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
