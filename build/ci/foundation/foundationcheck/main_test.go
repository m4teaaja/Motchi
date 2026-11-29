package main

import (
	"path/filepath"
	"testing"
)

var repoRoot = filepath.Join("..", "..", "..", "..")

func loadRepoPolicy(t *testing.T) *Policy {
	t.Helper()
	p, err := LoadPolicy(filepath.Join(repoRoot, "build", "ci", "foundation", "policy.json"))
	if err != nil {
		t.Fatal(err)
	}
	return p
}

// Each deliberately violating tree is rejected with exactly its rule; the clean tree passes.
func TestRejectedFixturesFailClosed(t *testing.T) {
	p := loadRepoPolicy(t)
	for _, check := range []string{"deps", "paths", "cmake"} {
		rules, err := runCase(p, rejectCase{check: check}, baseTree(), baseGraph())
		if err != nil || len(rules) != 0 {
			t.Errorf("clean %s tree: %v %v", check, rules, err)
		}
	}
	for _, c := range rejectCases() {
		c := c
		t.Run(c.name, func(t *testing.T) {
			rules, err := runCase(p, c, c.files, c.graph)
			if err != nil {
				t.Fatal(err)
			}
			if len(rules) != 1 || rules[0] != c.rule {
				t.Fatalf("want exactly %s, got %v", c.rule, rules)
			}
		})
	}
}

func TestPolicyConfigurationErrorsAreFatal(t *testing.T) {
	if _, err := LoadPolicy(filepath.Join(repoRoot, "build", "ci", "foundation", "missing.json")); err == nil {
		t.Fatal("missing policy must be an error")
	}
	if code := run([]string{"deps", "-policy", filepath.Join(repoRoot, "go.mod")}); code != 2 {
		t.Fatalf("malformed policy exit %d, want 2", code)
	}
	if code := run([]string{"nonsense", "-root", repoRoot}); code != 2 {
		t.Fatalf("unknown command exit %d, want 2", code)
	}
}

// Stale exceptions are violations, so a waiver cannot outlive its finding.
func TestStaleExceptionIsReported(t *testing.T) {
	p := &Policy{KnownExceptions: []Exception{{Rule: "absolute-user-path", Path: "docs/gone.md", Reason: "x"}}}
	r := &Report{}
	r.Finish(p, "absolute-user-path")
	if got := r.Rules(); len(got) != 1 || got[0] != "stale-exception" {
		t.Fatalf("got %v", got)
	}
}

// The repository itself is clean under its own policy (walk mode; CI also runs -git mode).
func TestRepositoryDependencies(t *testing.T) {
	p := loadRepoPolicy(t)
	files, err := ListFiles(repoRoot, false)
	if err != nil {
		t.Fatal(err)
	}
	r := CheckDeps(repoRoot, files, p)
	CheckGoMod(repoRoot, p, r)
	r.Finish(p)
	for _, v := range r.Violations {
		t.Errorf("%s %s: %s", v.Rule, v.Path, v.Detail)
	}
}
