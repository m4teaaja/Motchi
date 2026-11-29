package main

import (
	"bytes"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"strings"
)

var (
	// Workstation user directories. Built so the pattern text itself never matches.
	userPathRE = regexp.MustCompile(`(?i)\b[a-z]:\\` + `users\\[^\\\s]+|/home/[a-z_][a-z0-9_-]*/|/Users/[A-Za-z][A-Za-z0-9._-]*/`)
	keyMarker  = []byte("-----BEGIN " + "PRIVATE KEY-----")
	keyMarker2 = regexp.MustCompile(`-----BEGIN (RSA |EC |OPENSSH |ENCRYPTED )?` + `PRIVATE KEY-----`)
	embedRE    = regexp.MustCompile(`(?m)^//go:embed\s+.*\b(testdata|fixtures)\b`)
)

func hasSegment(rel string, names []string) bool {
	for _, seg := range strings.Split(rel, "/") {
		if contains(names, seg) {
			return true
		}
	}
	return false
}

// CheckPaths applies the forbidden-path, fixture-exclusion and content rules to the file list.
func CheckPaths(root string, files []string, p *Policy) *Report {
	r := &Report{}
	for _, f := range files {
		lower := strings.ToLower(f)
		base := path.Base(f)
		for _, b := range p.BlockedPaths {
			if strings.HasPrefix(f, b.Path) {
				r.Add("blocked-path", f, "%s", b.Reason)
			}
		}
		for _, d := range p.ForbiddenDirs {
			seg := strings.TrimSuffix(d, "/")
			if f == seg || strings.HasPrefix(f, d) || strings.Contains(f, "/"+d) {
				r.Add("build-output", f, "inside %s", d)
			}
		}
		if contains(p.ForbiddenExtensions, strings.ToLower(path.Ext(f))) || strings.HasSuffix(lower, ".tar.gz") {
			r.Add("forbidden-file-type", f, "binaries, keys, archives, dumps and logs never enter the repository")
		}
		for _, n := range p.ForbiddenNames {
			if base == n || (strings.HasPrefix(n, "id_") && strings.HasPrefix(base, n)) || (n == ".env" && strings.HasPrefix(base, ".env.")) {
				r.Add("forbidden-file-name", f, "credential or machine-local file name")
			}
		}
		layer := p.LayerOf(f)
		if layer != nil && !layer.NonShipping && !layer.FixturesAllowed && hasSegment(f, p.FixtureDirNames) {
			r.Add("fixture-in-shipping-tree", f, "fixtures belong under tests/ (layer %s ships)", layer.ID)
		}
		raw, err := os.ReadFile(filepath.Join(root, filepath.FromSlash(f)))
		if err != nil {
			r.Add("unreadable", f, "%v", err)
			continue
		}
		head := raw
		if len(head) > 8192 {
			head = head[:8192]
		}
		if bytes.IndexByte(head, 0) >= 0 {
			continue // binary fixture; no text rules
		}
		if userPathRE.Match(raw) {
			r.Add("absolute-user-path", f, "machine-local paths stay out of tracked files (use MOTCHI_REFERENCE_A/B)")
		}
		if bytes.Contains(raw, keyMarker) || keyMarker2.Match(raw) {
			r.Add("private-key-material", f, "private key block")
		}
		if strings.HasSuffix(f, ".go") && !strings.HasSuffix(f, "_test.go") && layer != nil && !layer.NonShipping && embedRE.Match(raw) {
			r.Add("fixture-in-shipping-tree", f, "shipping Go code embeds test data")
		}
	}
	return r
}
