// Package compatibility is the test-only reference validator for contracts/compatibility: the profile
// registry and the signed target custom metadata (TUF targets[*].custom.motchi). S05/S06 own the
// production verifier; it must accept and reject the same corpus.
package compatibility

import (
	"regexp"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

// Allowed is the single allowed-value namespace (allowed-values-v1.json).
type Allowed struct {
	Environments, Products, ArtifactKinds, Platforms, Channels, Profiles, ProfileStatuses, HostCapabilities []string
}

// Custom is a validated target custom record.
type Custom struct {
	Environment, Channel, DisplayVersion, SourceCommit string
	MinMinor, MaxMinor                                 int64
	Profiles                                           []string
	MinOsBuild, PromotionOrdinal                       int64
}

var (
	semverRE = regexp.MustCompile(`^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$`)
	commitRE = regexp.MustCompile(`^[0-9a-f]{40}$`)
)

func stringList(v any, where string, lo, hi int, allowed []string) ([]string, error) {
	a, err := strictjson.Array(v, where, lo, hi)
	if err != nil {
		return nil, err
	}
	seen := map[string]bool{}
	out := make([]string, 0, len(a))
	for _, e := range a {
		s, err := strictjson.Enum(e, where+"[]", allowed)
		if err != nil {
			return nil, err
		}
		if seen[s] {
			return nil, strictjson.Fail("invalid_value", "%s duplicates %q", where, s)
		}
		seen[s] = true
		out = append(out, s)
	}
	return out, nil
}

// ValidateCustom applies target-custom-v1.schema.json plus its cross-field rules.
func ValidateCustom(raw []byte, al Allowed) (*Custom, error) {
	v, err := strictjson.Parse(raw, 4096, 4)
	if err != nil {
		return nil, err
	}
	m, err := strictjson.Object(v, "custom", []string{"schema", "environment", "product", "artifactKind",
		"displayVersion", "platform", "runtimeAbi", "profiles", "compatibility", "channel", "promotionOrdinal", "sourceCommit"})
	if err != nil {
		return nil, err
	}
	c := &Custom{}
	if _, err := strictjson.Int(m["schema"], "schema", 1, 1); err != nil {
		return nil, err
	}
	if c.Environment, err = strictjson.Enum(m["environment"], "environment", al.Environments); err != nil {
		return nil, err
	}
	if _, err = strictjson.Enum(m["product"], "product", al.Products); err != nil {
		return nil, err
	}
	if _, err = strictjson.Enum(m["artifactKind"], "artifactKind", al.ArtifactKinds); err != nil {
		return nil, err
	}
	if c.DisplayVersion, err = strictjson.String(m["displayVersion"], "displayVersion", semverRE, 64); err != nil {
		return nil, err
	}
	if _, err = strictjson.Enum(m["platform"], "platform", al.Platforms); err != nil {
		return nil, err
	}
	abi, err := strictjson.Object(m["runtimeAbi"], "runtimeAbi", []string{"major", "minMinor", "maxMinor"})
	if err != nil {
		return nil, err
	}
	if _, err = strictjson.Int(abi["major"], "runtimeAbi.major", 1, 1); err != nil {
		return nil, err
	}
	if c.MinMinor, err = strictjson.Int(abi["minMinor"], "runtimeAbi.minMinor", 0, 65535); err != nil {
		return nil, err
	}
	if c.MaxMinor, err = strictjson.Int(abi["maxMinor"], "runtimeAbi.maxMinor", 0, 65535); err != nil {
		return nil, err
	}
	if c.MinMinor > c.MaxMinor {
		return nil, strictjson.Fail("invalid_value", "runtimeAbi minMinor above maxMinor")
	}
	if c.Profiles, err = stringList(m["profiles"], "profiles", 1, 8, al.Profiles); err != nil {
		return nil, err
	}
	compat, err := strictjson.Object(m["compatibility"], "compatibility", []string{"minOsBuild"})
	if err != nil {
		return nil, err
	}
	if c.MinOsBuild, err = strictjson.Int(compat["minOsBuild"], "compatibility.minOsBuild", 22000, 99999); err != nil {
		return nil, err
	}
	if c.Channel, err = strictjson.Enum(m["channel"], "channel", al.Channels); err != nil {
		return nil, err
	}
	if c.PromotionOrdinal, err = strictjson.Int(m["promotionOrdinal"], "promotionOrdinal", 1, 9007199254740991); err != nil {
		return nil, err
	}
	if c.SourceCommit, err = strictjson.String(m["sourceCommit"], "sourceCommit", commitRE, 40); err != nil {
		return nil, err
	}
	return c, nil
}

// Host describes what the executing host offers when choosing a target.
type Host struct {
	Profile  string
	AbiMinor int64
	OsBuild  int64
}

// Compatible reports whether a verified target may be selected for host. The runtime still negotiates
// Runtime V1 against its actual host before allocation; this check happens before download.
func Compatible(c *Custom, h Host) bool {
	if h.AbiMinor < c.MinMinor || h.OsBuild < c.MinOsBuild {
		return false
	}
	for _, p := range c.Profiles {
		if p == h.Profile {
			return true
		}
	}
	return false
}
