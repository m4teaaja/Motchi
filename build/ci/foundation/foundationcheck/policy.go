package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"sort"
	"strings"
)

// Layer is one ownership/dependency unit of the repository.
type Layer struct {
	ID                      string   `json:"id"`
	Paths                   []string `json:"paths"`
	Allow                   []string `json:"allow"`
	NonShipping             bool     `json:"nonShipping"`
	FixturesAllowed         bool     `json:"fixturesAllowed"`
	SystemIncludesOnly      []string `json:"systemIncludesOnly"`
	ForbiddenSystemIncludes []string `json:"forbiddenSystemIncludes"`
}

// Exception is a reviewed, path-scoped waiver of one rule.
type Exception struct {
	Rule   string `json:"rule"`
	Path   string `json:"path"`
	Reason string `json:"reason"`
}

// Policy is build/ci/foundation/policy.json.
type Policy struct {
	Schema                     int      `json:"schema"`
	Description                string   `json:"description"`
	Module                     string   `json:"module"`
	Layers                     []Layer  `json:"layers"`
	ForbiddenSystemIncludesAll []string `json:"forbiddenSystemIncludesAll"`
	ForbiddenNetworkIncludes   []string `json:"forbiddenNetworkIncludes"`
	NetworkAllowedLayers       []string `json:"networkAllowedLayers"`
	GeneratedIncludes          []string `json:"generatedIncludes"`
	ExternalGoModules          []string `json:"externalGoModules"`
	CMakeNeutralTargets        []string `json:"cmakeNeutralTargets"`
	BlockedPaths               []struct {
		Path   string `json:"path"`
		Reason string `json:"reason"`
	} `json:"blockedPaths"`
	ForbiddenExtensions []string    `json:"forbiddenExtensions"`
	ForbiddenNames      []string    `json:"forbiddenNames"`
	ForbiddenDirs       []string    `json:"forbiddenDirs"`
	FixtureDirNames     []string    `json:"fixtureDirNames"`
	KnownExceptions     []Exception `json:"knownExceptions"`
}

// LoadPolicy reads and validates the policy; any inconsistency is a configuration error.
func LoadPolicy(path string) (*Policy, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	var p Policy
	if err := dec.Decode(&p); err != nil {
		return nil, fmt.Errorf("policy: %w", err)
	}
	if p.Schema != 1 || p.Module == "" || len(p.Layers) == 0 {
		return nil, fmt.Errorf("policy: schema 1, module and layers are required")
	}
	ids := map[string]bool{}
	for _, l := range p.Layers {
		if ids[l.ID] {
			return nil, fmt.Errorf("policy: duplicate layer %s", l.ID)
		}
		ids[l.ID] = true
	}
	for _, l := range p.Layers {
		for _, a := range l.Allow {
			if a != "*" && !ids[a] {
				return nil, fmt.Errorf("policy: layer %s allows unknown layer %s", l.ID, a)
			}
		}
		if len(l.Paths) == 0 {
			return nil, fmt.Errorf("policy: layer %s has no paths", l.ID)
		}
	}
	return &p, nil
}

// LayerOf returns the layer owning a repository-relative slash path (longest prefix), or nil.
func (p *Policy) LayerOf(rel string) *Layer {
	var best *Layer
	bestLen := -1
	for i := range p.Layers {
		for _, prefix := range p.Layers[i].Paths {
			match := rel == prefix || (strings.HasSuffix(prefix, "/") && strings.HasPrefix(rel, prefix))
			if match && len(prefix) > bestLen {
				best, bestLen = &p.Layers[i], len(prefix)
			}
		}
	}
	return best
}

func (p *Policy) layer(id string) *Layer {
	for i := range p.Layers {
		if p.Layers[i].ID == id {
			return &p.Layers[i]
		}
	}
	return nil
}

// EdgeAllowed reports whether code in layer from may depend on layer to.
func (p *Policy) EdgeAllowed(from, to *Layer) bool {
	if from.ID == to.ID {
		return true
	}
	if !from.NonShipping && to.NonShipping {
		return false
	}
	for _, a := range from.Allow {
		if a == "*" || a == to.ID {
			return true
		}
	}
	return false
}

func contains(list []string, s string) bool {
	for _, x := range list {
		if x == s {
			return true
		}
	}
	return false
}

// Violation is one fail-closed finding.
type Violation struct {
	Rule, Path, Detail string
}

// Report collects violations and applies reviewed exceptions.
type Report struct {
	Violations []Violation
	Excepted   []Violation
	used       map[int]bool
}

func (r *Report) Add(rule, path, format string, a ...any) {
	r.Violations = append(r.Violations, Violation{rule, path, fmt.Sprintf(format, a...)})
}

// Finish moves excepted findings aside and flags stale exceptions for the given rules.
func (r *Report) Finish(p *Policy, rules ...string) {
	r.used = map[int]bool{}
	var kept []Violation
	for _, v := range r.Violations {
		waived := false
		for i, e := range p.KnownExceptions {
			if e.Rule == v.Rule && e.Path == v.Path {
				waived, r.used[i] = true, true
			}
		}
		if waived {
			r.Excepted = append(r.Excepted, v)
		} else {
			kept = append(kept, v)
		}
	}
	r.Violations = kept
	for i, e := range p.KnownExceptions {
		if contains(rules, e.Rule) && !r.used[i] {
			r.Add("stale-exception", e.Path, "exception for %s no longer matches a finding; remove it", e.Rule)
		}
	}
	sort.Slice(r.Violations, func(i, j int) bool {
		if r.Violations[i].Rule != r.Violations[j].Rule {
			return r.Violations[i].Rule < r.Violations[j].Rule
		}
		return r.Violations[i].Path < r.Violations[j].Path
	})
}

// Print writes the report and returns the process exit code.
func (r *Report) Print(name string, scanned int) int {
	for _, v := range r.Excepted {
		fmt.Printf("EXCEPTION %s %s: %s\n", v.Rule, v.Path, v.Detail)
	}
	for _, v := range r.Violations {
		fmt.Printf("VIOLATION %s %s: %s\n", v.Rule, v.Path, v.Detail)
	}
	fmt.Printf("%s: %d inputs, %d violations, %d reviewed exceptions\n", name, scanned, len(r.Violations), len(r.Excepted))
	if len(r.Violations) > 0 {
		return 1
	}
	return 0
}

// Rules lists the distinct rules of the remaining violations.
func (r *Report) Rules() []string {
	seen := map[string]bool{}
	var out []string
	for _, v := range r.Violations {
		if !seen[v.Rule] {
			seen[v.Rule] = true
			out = append(out, v.Rule)
		}
	}
	sort.Strings(out)
	return out
}
