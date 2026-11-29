package main

import (
	"bufio"
	"bytes"
	"go/parser"
	"go/token"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
)

// ListFiles returns repository-relative slash paths: tracked files when useGit is set (the packaged
// truth), otherwise every file under root except .git and out/.
func ListFiles(root string, useGit bool) ([]string, error) {
	if useGit {
		cmd := exec.Command("git", "-C", root, "ls-files", "-z", "--cached")
		out, err := cmd.Output()
		if err != nil {
			return nil, err
		}
		var files []string
		for _, f := range bytes.Split(out, []byte{0}) {
			if len(f) > 0 {
				files = append(files, string(f))
			}
		}
		return files, nil
	}
	var files []string
	err := filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(root, p)
		rel = filepath.ToSlash(rel)
		if rel == ".git" && !d.IsDir() {
			return nil // linked worktree: .git is a pointer file
		}
		if d.IsDir() {
			if rel == ".git" || rel == "out" {
				return filepath.SkipDir
			}
			return nil
		}
		files = append(files, rel)
		return nil
	})
	return files, err
}

var (
	cExt      = map[string]bool{".h": true, ".hpp": true, ".c": true, ".cc": true, ".cpp": true, ".inc": true, ".ipp": true}
	includeRE = regexp.MustCompile(`^\s*#\s*include\s*([<"])([^>"]+)[>"]`)
)

func isSource(rel string) bool {
	return cExt[strings.ToLower(path.Ext(rel))] || strings.HasSuffix(rel, ".go")
}

// includeRoots are repository directories named "include" (the public header roots).
func includeRoots(files []string) []string {
	seen := map[string]bool{}
	var roots []string
	for _, f := range files {
		parts := strings.Split(f, "/")
		for i, s := range parts[:len(parts)-1] {
			if s == "include" {
				r := strings.Join(parts[:i+1], "/")
				if !seen[r] {
					seen[r] = true
					roots = append(roots, r)
				}
			}
		}
	}
	return roots
}

func matchesAny(patterns []string, s string) bool {
	for _, p := range patterns {
		if ok, _ := path.Match(p, s); ok {
			return true
		}
	}
	return false
}

// CheckDeps enforces include and import direction for every C/C++ and Go source file.
func CheckDeps(root string, files []string, p *Policy) *Report {
	r := &Report{}
	roots := includeRoots(files)
	tracked := map[string]bool{}
	for _, f := range files {
		tracked[f] = true
	}
	resolve := func(from, inc string) (string, bool) {
		cands := []string{path.Join(path.Dir(from), inc)}
		for _, rt := range roots {
			cands = append(cands, path.Join(rt, inc))
		}
		for _, c := range cands {
			if tracked[c] {
				return c, true
			}
		}
		return "", false
	}
	for _, f := range files {
		if !isSource(f) {
			continue
		}
		from := p.LayerOf(f)
		if from == nil {
			r.Add("unclassified-source", f, "source file outside every policy layer")
			continue
		}
		raw, err := os.ReadFile(filepath.Join(root, filepath.FromSlash(f)))
		if err != nil {
			r.Add("unreadable", f, "%v", err)
			continue
		}
		if strings.HasSuffix(f, ".go") {
			checkGo(r, p, f, raw, from)
			continue
		}
		sc := bufio.NewScanner(bytes.NewReader(raw))
		sc.Buffer(make([]byte, 1<<20), 1<<20)
		for sc.Scan() {
			m := includeRE.FindStringSubmatch(sc.Text())
			if m == nil {
				continue
			}
			inc := m[2]
			lower := strings.ToLower(inc)
			if contains(p.ForbiddenSystemIncludesAll, lower) {
				r.Add("forbidden-include", f, "%s: JVM/JNI types never cross a product boundary", inc)
				continue
			}
			if contains(p.ForbiddenNetworkIncludes, lower) && !contains(p.NetworkAllowedLayers, from.ID) {
				r.Add("forbidden-include", f, "%s: no networking in layer %s", inc, from.ID)
				continue
			}
			if contains(from.ForbiddenSystemIncludes, lower) {
				r.Add("forbidden-include", f, "%s is forbidden in layer %s", inc, from.ID)
				continue
			}
			target, found := resolve(f, inc)
			if !found {
				if m[1] == "\"" && !matchesAny(p.GeneratedIncludes, path.Base(inc)) {
					r.Add("unresolved-include", f, "%q resolves to no repository file", inc)
				} else if from.SystemIncludesOnly != nil && !contains(from.SystemIncludesOnly, lower) {
					r.Add("forbidden-include", f, "%s: layer %s permits only %v", inc, from.ID, from.SystemIncludesOnly)
				}
				continue
			}
			to := p.LayerOf(target)
			if to == nil {
				r.Add("unclassified-dependency", f, "includes %s outside every layer", target)
				continue
			}
			if !p.EdgeAllowed(from, to) {
				r.Add("forbidden-dependency", f, "%s -> %s (%s)", from.ID, to.ID, target)
			}
		}
	}
	return r
}

func checkGo(r *Report, p *Policy, f string, raw []byte, from *Layer) {
	fset := token.NewFileSet()
	af, err := parser.ParseFile(fset, f, raw, parser.ImportsOnly)
	if err != nil {
		r.Add("unreadable", f, "go: %v", err)
		return
	}
	for _, imp := range af.Imports {
		ip, _ := strconv.Unquote(imp.Path.Value)
		first := strings.SplitN(ip, "/", 2)[0]
		if !strings.Contains(first, ".") {
			continue // standard library
		}
		if ip != p.Module && !strings.HasPrefix(ip, p.Module+"/") {
			allowed := false
			for _, m := range p.ExternalGoModules {
				allowed = allowed || ip == m || strings.HasPrefix(ip, m+"/")
			}
			if !allowed {
				r.Add("external-dependency", f, "%s is not an approved module", ip)
			}
			continue
		}
		target := strings.TrimPrefix(strings.TrimPrefix(ip, p.Module), "/") + "/"
		to := p.LayerOf(target)
		if to == nil {
			r.Add("unclassified-dependency", f, "imports %s outside every layer", ip)
			continue
		}
		if !p.EdgeAllowed(from, to) {
			r.Add("forbidden-dependency", f, "%s -> %s (%s)", from.ID, to.ID, ip)
		}
	}
}

// CheckGoMod rejects requirements that are not approved external modules.
func CheckGoMod(root string, p *Policy, r *Report) {
	raw, err := os.ReadFile(filepath.Join(root, "go.mod"))
	if err != nil {
		return
	}
	inBlock := false
	for _, line := range strings.Split(string(raw), "\n") {
		line = strings.TrimSpace(strings.SplitN(line, "//", 2)[0])
		switch {
		case line == "require (":
			inBlock = true
			continue
		case inBlock && line == ")":
			inBlock = false
			continue
		}
		var mod string
		if strings.HasPrefix(line, "require ") {
			mod = strings.Fields(strings.TrimPrefix(line, "require "))[0]
		} else if inBlock && line != "" {
			mod = strings.Fields(line)[0]
		}
		if mod != "" && !contains(p.ExternalGoModules, mod) {
			r.Add("external-dependency", "go.mod", "requires unapproved module %s", mod)
		}
	}
}
