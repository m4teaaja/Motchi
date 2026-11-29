// Command foundationcheck enforces the Motchi repository policy (build/ci/foundation/policy.json):
//
//	deps        include/import dependency direction for C, C++ and Go sources, approved Go modules
//	paths       forbidden paths, file types and names, fixture exclusion from shipping trees, workstation
//	            paths and private key material in tracked text
//	cmake-graph packaging graph of a configured CMake build tree (file-API codemodel)
//	selftest    deliberately violating fixture trees: every rule must reject, the clean tree must pass
//
// Exit status: 0 clean, 1 violations, 2 usage or configuration error. Tooling only; never packaged.
package main

import (
	"flag"
	"fmt"
	"os"
	"path/filepath"
)

func main() {
	os.Exit(run(os.Args[1:]))
}

func run(args []string) int {
	if len(args) == 0 {
		fmt.Fprintln(os.Stderr, "usage: foundationcheck <deps|paths|cmake-graph|selftest> [-root dir] [-policy file] [-git] [-build dir] [-links file]")
		return 2
	}
	fs := flag.NewFlagSet(args[0], flag.ContinueOnError)
	root := fs.String("root", ".", "repository root")
	policyPath := fs.String("policy", "", "policy file (default <root>/build/ci/foundation/policy.json)")
	useGit := fs.Bool("git", false, "check tracked files (git ls-files) instead of walking the tree")
	buildDir := fs.String("build", "", "configured CMake build directory (cmake-graph)")
	linksFile := fs.String("links", "", "same-configure Graphviz file (default <build>/direct-links.dot)")
	if err := fs.Parse(args[1:]); err != nil {
		return 2
	}
	if *policyPath == "" {
		*policyPath = filepath.Join(*root, "build", "ci", "foundation", "policy.json")
	}
	p, err := LoadPolicy(*policyPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 2
	}
	switch args[0] {
	case "deps", "paths":
		files, err := ListFiles(*root, *useGit)
		if err != nil {
			fmt.Fprintln(os.Stderr, "listing files:", err)
			return 2
		}
		if len(files) == 0 {
			fmt.Fprintln(os.Stderr, "no files to check")
			return 2
		}
		var r *Report
		if args[0] == "deps" {
			r = CheckDeps(*root, files, p)
			CheckGoMod(*root, p, r)
			r.Finish(p, "forbidden-dependency", "forbidden-include", "unresolved-include")
		} else {
			r = CheckPaths(*root, files, p)
			r.Finish(p, "absolute-user-path", "forbidden-file-type", "forbidden-file-name", "build-output",
				"fixture-in-shipping-tree", "blocked-path", "private-key-material")
		}
		return r.Print(args[0], len(files))
	case "cmake-graph":
		if *buildDir == "" {
			fmt.Fprintln(os.Stderr, "cmake-graph needs -build")
			return 2
		}
		if *linksFile == "" {
			*linksFile = filepath.Join(*buildDir, "direct-links.dot")
		}
		links, err := loadDirectCMakeLinks(*linksFile)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 2
		}
		targets, err := LoadCodemodel(*buildDir)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 2
		}
		if len(targets) == 0 {
			fmt.Fprintln(os.Stderr, "codemodel has no targets")
			return 2
		}
		r := CheckCMakeGraph(targets, p, links)
		r.Finish(p)
		return r.Print("cmake-graph", len(targets))
	case "selftest":
		if SelfTest(p) != 0 {
			return 1
		}
		return 0
	default:
		fmt.Fprintf(os.Stderr, "unknown command %q\n", args[0])
		return 2
	}
}
