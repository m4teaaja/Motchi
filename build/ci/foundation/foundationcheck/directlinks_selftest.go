package main

import (
	_ "embed"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// Trimmed from the Windows CI preset's main Graphviz output on CMake 3.31.6-msvc6.
//
//go:embed testdata/cmake-3.31-direct-links.dot
var cmake331Links string

func selfTestDirectLinks(p *Policy) (int, int) {
	const ui = "motchi_runtime_ui"
	const platform = "motchi_platform_windows"
	const gfx = "motchi_runtime_gfx"
	const config = "motchi_runtime_config"
	const shell = "motchi_shell"
	const core = "motchi_runtime_core"
	const forbidden = "forbidden-dependency"

	appendDOT := func(graph, statements string) string {
		return strings.TrimSuffix(strings.TrimSpace(graph), "}") + statements + "\n}"
	}
	cases := []struct {
		name, dot, source, rule string
		missing                 bool
	}{
		{name: "cmake-3.31-allowed-indirect", dot: cmake331Links},
		{name: "cmake-direct-ui-platform", dot: appendDOT(cmake331Links,
			"    \"node29\" -> \"node4\" [ style = dotted ] // motchi_runtime_ui -> motchi_platform_windows"),
			source: ui, rule: forbidden},
		{name: "cmake-missing-direct-links", missing: true},
		{name: "cmake-empty-direct-links"},
		{name: "cmake-malformed-direct-links", dot: appendDOT(cmake331Links, "    \"node29\" -> \"node4\"")},
		{name: "cmake-illegal-downstream-link", dot: appendDOT(cmake331Links, strings.Join([]string{
			"    \"node100\" [ label = \"motchi_shell\", shape = egg ];",
			"    \"node101\" [ label = \"motchi_runtime_core\", shape = octagon ];",
			"    \"node100\" -> \"node101\" [ style = dotted ] // motchi_shell -> motchi_runtime_core",
		}, "\n")), source: shell, rule: forbidden},
	}
	dir, err := os.MkdirTemp("", "motchi-direct-links-")
	if err != nil {
		fmt.Printf("FAIL selftest direct-link fixture setup: %v\n", err)
		return len(cases), len(cases)
	}
	defer os.RemoveAll(dir)
	failures := 0
	for _, c := range cases {
		file := filepath.Join(dir, c.name+".dot")
		if !c.missing {
			if err := os.WriteFile(file, []byte(c.dot), 0o600); err != nil {
				fmt.Printf("FAIL selftest %s: %v\n", c.name, err)
				failures++
				continue
			}
		}
		links, err := loadDirectCMakeLinks(file)
		invalid := c.missing || c.dot == "" || c.name == "cmake-malformed-direct-links"
		if invalid {
			if err == nil {
				fmt.Printf("FAIL selftest %s: accepted invalid graph\n", c.name)
				failures++
			} else {
				fmt.Printf("PASS selftest %s: rejected invalid graph\n", c.name)
			}
			continue
		}
		if err != nil {
			fmt.Printf("FAIL selftest %s: %v\n", c.name, err)
			failures++
			continue
		}
		graph := baseGraph()
		for _, t := range []*cmTarget{
			target(ui, "client/runtime/ui", "STATIC_LIBRARY", "ship/lib/ui.lib", config, gfx, platform),
			target(config, "client/runtime/config", "STATIC_LIBRARY", "ship/lib/config.lib", platform),
			target(gfx, "client/runtime/gfx", "STATIC_LIBRARY", "ship/lib/gfx.lib", platform),
		} {
			graph[t.ID] = t
		}
		if c.source == shell {
			t := target(shell, "client/startup", "EXECUTABLE", "ship/bin/shell.exe", core)
			graph[t.ID] = t
		}
		report := CheckCMakeGraph(graph, p, links)
		report.Finish(&Policy{})
		wantClean := c.rule == "" && len(report.Violations) == 0
		wantViolation := c.rule != "" && len(report.Violations) == 1 &&
			report.Violations[0].Rule == c.rule && report.Violations[0].Path == c.source
		switch {
		case wantClean:
			fmt.Printf("PASS selftest %s: accepted\n", c.name)
		case wantViolation:
			fmt.Printf("PASS selftest %s: rejected with %s\n", c.name, c.rule)
		default:
			fmt.Printf("FAIL selftest %s: unexpected violations: %v\n", c.name, report.Violations)
			failures++
		}
	}
	return len(cases), failures
}
