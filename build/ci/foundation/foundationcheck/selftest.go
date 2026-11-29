package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// rejectCase is a deliberately violating fixture tree. The check must fail with exactly the expected
// rule; any other outcome (pass, different rule, configuration error) fails the self-test.
type rejectCase struct {
	name  string
	check string // deps | paths | cmake
	rule  string
	files map[string]string
	graph map[string]*cmTarget
}

// A minimal clean tree every case starts from; it must pass all checks.
func baseTree() map[string]string {
	return map[string]string{
		"contracts/runtime/include/motchi/runtime_v1.h":   "#include <stdint.h>\n",
		"client/runtime/core/include/motchi/core/a.h":     "#include \"motchi/runtime_v1.h\"\n",
		"client/runtime/core/src/a.cpp":                   "#include \"motchi/core/a.h\"\n#include <string>\n",
		"client/platform/windows/src/p.cpp":               "#include <windows.h>\n",
		"client/host/standalone/main.cpp":                 "#include \"motchi/core/a.h\"\n",
		"tests/contract/t.cpp":                            "#include \"motchi/core/a.h\"\n",
		"service/cmd/svc/main.go":                         "package main\n\nimport \"fmt\"\n\nfunc main() { fmt.Println() }\n",
		"docs/readme.md":                                  "documentation\n",
		"contracts/startup/fixtures/pipe-v1/frames/x.bin": "\x00\x01",
	}
}

func target(name, src, typ string, artifact string, deps ...string) *cmTarget {
	t := &cmTarget{Name: name, ID: name + "::@", Type: typ}
	t.Paths.Source = src
	if artifact != "" {
		t.Artifacts = append(t.Artifacts, struct {
			Path string `json:"path"`
		}{artifact})
	}
	for _, d := range deps {
		t.Dependencies = append(t.Dependencies, struct {
			ID string `json:"id"`
		}{d + "::@"})
	}
	return t
}

func baseGraph() map[string]*cmTarget {
	g := map[string]*cmTarget{}
	for _, t := range []*cmTarget{
		target("motchi_runtime_core", "client/runtime/core", "STATIC_LIBRARY", "ship/lib/motchi_runtime_core.lib"),
		target("motchi_platform_windows", "client/platform/windows", "STATIC_LIBRARY", "ship/lib/motchi_platform_windows.lib"),
		target("contract_tests", "tests/contract", "EXECUTABLE", "test/bin/contract_tests.exe", "motchi_runtime_core"),
	} {
		g[t.ID] = t
	}
	return g
}

func rejectCases() []rejectCase {
	userDir := "C:" + `\` + "Users" + `\` + "someone" + `\` + "work"
	keyBlock := "-----BEGIN " + "PRIVATE KEY-----\nAAAA\n-----END " + "PRIVATE KEY-----\n"
	with := func(extra map[string]string) map[string]string {
		m := baseTree()
		for k, v := range extra {
			m[k] = v
		}
		return m
	}
	graphWith := func(ts ...*cmTarget) map[string]*cmTarget {
		g := baseGraph()
		for _, t := range ts {
			g[t.ID] = t
		}
		return g
	}
	return []rejectCase{
		{"runtime-includes-host", "deps", "forbidden-dependency", with(map[string]string{
			"client/host/common/include/motchi/host/h.h": "#pragma once\n",
			"client/runtime/core/src/b.cpp":              "#include \"motchi/host/h.h\"\n"}), nil},
		{"shell-includes-runtime", "deps", "forbidden-dependency", with(map[string]string{
			"client/startup/shell.cpp": "#include \"motchi/core/a.h\"\n"}), nil},
		{"shipping-includes-test", "deps", "forbidden-dependency", with(map[string]string{
			"tests/contract/include/motchi/fake/f.h": "#pragma once\n",
			"client/runtime/core/src/c.cpp":          "#include \"motchi/fake/f.h\"\n"}), nil},
		{"runtime-networking", "deps", "forbidden-include", with(map[string]string{
			"client/runtime/core/src/n.cpp": "#include <winhttp.h>\n"}), nil},
		{"jni-in-runtime", "deps", "forbidden-include", with(map[string]string{
			"client/runtime/core/src/j.cpp": "#include <jni.h>\n"}), nil},
		{"contract-includes-os", "deps", "forbidden-include", with(map[string]string{
			"contracts/runtime/include/motchi/bad.h": "#include <windows.h>\n"}), nil},
		{"unresolved-include", "deps", "unresolved-include", with(map[string]string{
			"client/runtime/core/src/u.cpp": "#include \"motchi/core/missing.h\"\n"}), nil},
		{"unclassified-source", "deps", "unclassified-source", with(map[string]string{
			"scratch/tool.cpp": "int main() { return 0; }\n"}), nil},
		{"service-imports-client", "deps", "forbidden-dependency", with(map[string]string{
			"client/provisioner/p/p.go": "package p\n",
			"service/identity/i.go":     "package identity\n\nimport _ \"github.com/m4teaaja/Motchi/client/provisioner/p\"\n"}), nil},
		{"service-imports-tests", "deps", "forbidden-dependency", with(map[string]string{
			"tests/contract/fake/fake.go": "package fake\n",
			"service/identity/i.go":       "package identity\n\nimport _ \"github.com/m4teaaja/Motchi/tests/contract/fake\"\n"}), nil},
		{"unapproved-go-module", "deps", "external-dependency", with(map[string]string{
			"service/identity/i.go": "package identity\n\nimport _ \"example.com/unvetted/lib\"\n"}), nil},
		{"blocked-game-host", "paths", "blocked-path", with(map[string]string{
			"client/host/minecraft/adapter.cpp": "// not approved\n"}), nil},
		{"committed-binary", "paths", "forbidden-file-type", with(map[string]string{
			"client/runtime/core/lib/old.dll": "MZ\x00"}), nil},
		{"committed-key", "paths", "forbidden-file-type", with(map[string]string{
			"release/policy/root.pem": "placeholder\n"}), nil},
		{"private-key-block", "paths", "private-key-material", with(map[string]string{
			"service/identity/key.txt": keyBlock}), nil},
		{"env-file", "paths", "forbidden-file-name", with(map[string]string{
			"service/.env": "X=1\n"}), nil},
		{"build-output-tracked", "paths", "build-output", with(map[string]string{
			"out/build/x/CMakeCache.txt.copy": "cache\n"}), nil},
		{"fixture-in-shipping-tree", "paths", "fixture-in-shipping-tree", with(map[string]string{
			"client/runtime/core/fixtures/fake_account.json": "{}\n"}), nil},
		{"workstation-path", "paths", "absolute-user-path", with(map[string]string{
			"client/runtime/core/src/p.cpp": "// see " + userDir + "\n"}), nil},
		{"cmake-shipping-links-test", "cmake", "shipping-depends-on-test", nil, graphWith(
			target("fixture_lib", "tests/contract", "STATIC_LIBRARY", "test/lib/fixture_lib.lib"),
			target("motchi_runtime_bad", "client/runtime/core", "STATIC_LIBRARY", "ship/lib/bad.lib", "fixture_lib"))},
		{"cmake-shell-links-runtime", "cmake", "forbidden-dependency", nil, graphWith(
			target("motchi_shell", "client/startup", "EXECUTABLE", "ship/bin/shell.exe", "motchi_runtime_core"))},
		{"cmake-shipping-compiles-fixture", "cmake", "fixture-in-shipping-target", nil, func() map[string]*cmTarget {
			t := target("motchi_runtime_fx", "client/runtime/core", "STATIC_LIBRARY", "ship/lib/fx.lib")
			t.Sources = append(t.Sources, struct {
				Path        string `json:"path"`
				IsGenerated bool   `json:"isGenerated"`
			}{"tests/contract/fixture_hooks.cpp", false})
			return graphWith(t)
		}()},
		{"cmake-output-not-isolated", "cmake", "output-not-isolated", nil, graphWith(
			target("contract_misplaced", "tests/contract", "EXECUTABLE", "ship/bin/contract_misplaced.exe"))},
	}
}

func writeTree(dir string, files map[string]string) ([]string, error) {
	var list []string
	for rel, content := range files {
		p := filepath.Join(dir, filepath.FromSlash(rel))
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			return nil, err
		}
		if err := os.WriteFile(p, []byte(content), 0o644); err != nil {
			return nil, err
		}
		list = append(list, rel)
	}
	return list, nil
}

func runCase(p *Policy, c rejectCase, files map[string]string, graph map[string]*cmTarget) ([]string, error) {
	var r *Report
	switch c.check {
	case "cmake":
		r = CheckCMakeGraph(graph, p, nil)
	default:
		dir, err := os.MkdirTemp("", "motchi-foundation-")
		if err != nil {
			return nil, err
		}
		defer os.RemoveAll(dir)
		list, err := writeTree(dir, files)
		if err != nil {
			return nil, err
		}
		if c.check == "deps" {
			r = CheckDeps(dir, list, p)
		} else {
			r = CheckPaths(dir, list, p)
		}
	}
	r.Finish(&Policy{}, nil...)
	return r.Rules(), nil
}

// SelfTest proves every rule fails closed and the clean base tree passes. Returns failures.
func SelfTest(p *Policy) int {
	failures := 0
	for _, check := range []string{"deps", "paths", "cmake"} {
		rules, err := runCase(p, rejectCase{check: check}, baseTree(), baseGraph())
		if err != nil || len(rules) != 0 {
			fmt.Printf("FAIL selftest clean-%s: expected no violations, got %v %v\n", check, rules, err)
			failures++
		} else {
			fmt.Printf("PASS selftest clean-%s: accepted\n", check)
		}
	}
	for _, c := range rejectCases() {
		rules, err := runCase(p, c, c.files, c.graph)
		ok := err == nil && len(rules) == 1 && rules[0] == c.rule
		if ok {
			fmt.Printf("PASS selftest %s: rejected with %s\n", c.name, c.rule)
		} else {
			fmt.Printf("FAIL selftest %s: want exactly %s, got %s %v\n", c.name, c.rule, strings.Join(rules, ","), err)
			failures++
		}
	}
	linkCases, linkFailures := selfTestDirectLinks(p)
	failures += linkFailures
	fmt.Printf("selftest: %d cases, %d failures\n", len(rejectCases())+3+linkCases, failures)
	return failures
}
