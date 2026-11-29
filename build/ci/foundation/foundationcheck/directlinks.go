package main

import (
	"fmt"
	"os"
	"regexp"
	"strings"
)

type directCMakeLinks map[string]map[string]bool

var (
	graphHeader     = regexp.MustCompile("^digraph \"[^\"]+\" \\{$")
	graphNode       = regexp.MustCompile("^\"(node[0-9]+)\" \\[ label = \"([^\"\\\\]+)\", shape = [a-z]+ \\];$")
	graphEdge       = regexp.MustCompile("^\"(node[0-9]+)\" -> \"(node[0-9]+)\"(?: \\[ style = (?:dotted|dashed) \\])? +// (.+) -> (.+)$")
	graphLegendLine = regexp.MustCompile("^(?:label = \"Legend\";|color = black;|edge \\[ style = invis \\];|legendNode[0-9]+ (?:\\[ label = \"[^\"]+\", shape = [a-z]+ \\]|-> legendNode[0-9]+(?: \\[ (?:label = \"[^\"]+\", )?style = [a-z]+ \\])?);)$")
)

// Parse the main graph emitted by CMake --graphviz. Node IDs and labels must agree
// with each edge comment. Reject partial graphs and unrecognized statements, since
// a silently dropped edge could make a forbidden direct link look transitive.
func loadDirectCMakeLinks(file string) (directCMakeLinks, error) {
	raw, err := os.ReadFile(file)
	if err != nil {
		return nil, fmt.Errorf("read CMake direct-link graph: %w", err)
	}
	lines := strings.Split(strings.TrimSpace(string(raw)), "\n")
	for i := range lines {
		lines[i] = strings.TrimSpace(lines[i])
	}
	bad := func(line int) (directCMakeLinks, error) {
		return nil, fmt.Errorf("unparsable CMake direct-link graph %s at line %d (expected nonempty CMake Graphviz output)", file, line)
	}
	if len(lines) < 6 || !graphHeader.MatchString(lines[0]) || lines[1] != "node [" ||
		lines[2] != "fontsize = \"12\"" || lines[3] != "];" || lines[4] != "subgraph clusterLegend {" ||
		lines[len(lines)-1] != "}" {
		return bad(1)
	}
	i := 5
	for ; i < len(lines)-1 && graphLegendLine.MatchString(lines[i]); i++ {
	}
	if i == len(lines)-1 || lines[i] != "}" {
		return bad(i + 1)
	}
	nodes := map[string]string{}
	links := directCMakeLinks{}
	edges := 0
	for i++; i < len(lines)-1; i++ {
		line := lines[i]
		if m := graphNode.FindStringSubmatch(line); m != nil && nodes[m[1]] == "" && links[m[2]] == nil {
			nodes[m[1]] = m[2]
			links[m[2]] = map[string]bool{}
			continue
		}
		m := graphEdge.FindStringSubmatch(line)
		if m == nil || nodes[m[1]] != m[3] || nodes[m[2]] != m[4] {
			return bad(i + 1)
		}
		links[m[3]][m[4]] = true
		edges++
	}
	if edges == 0 {
		return bad(i + 1)
	}
	return links, nil
}

func (links directCMakeLinks) allowedIndirect(from, to string, allowed func(string, string) bool) bool {
	if links[from][to] {
		return false
	}
	seen := map[string]bool{from: true}
	queue := []string{from}
	for len(queue) != 0 {
		current := queue[0]
		queue = queue[1:]
		for next := range links[current] {
			if seen[next] || !allowed(current, next) {
				continue
			}
			if next == to {
				return true
			}
			seen[next] = true
			queue = append(queue, next)
		}
	}
	return false
}
