package main

import (
	"encoding/json"
	"fmt"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
)

type cmIndex struct {
	Reply map[string]json.RawMessage `json:"reply"`
}

type cmRef struct {
	Kind     string `json:"kind"`
	JSONFile string `json:"jsonFile"`
}

type cmCodemodel struct {
	Paths struct {
		Source string `json:"source"`
		Build  string `json:"build"`
	} `json:"paths"`
	Configurations []struct {
		Name    string `json:"name"`
		Targets []struct {
			Name     string `json:"name"`
			ID       string `json:"id"`
			JSONFile string `json:"jsonFile"`
		} `json:"targets"`
	} `json:"configurations"`
}

type cmTarget struct {
	Name  string `json:"name"`
	ID    string `json:"id"`
	Type  string `json:"type"`
	Paths struct {
		Source string `json:"source"`
	} `json:"paths"`
	Artifacts []struct {
		Path string `json:"path"`
	} `json:"artifacts"`
	Sources []struct {
		Path        string `json:"path"`
		IsGenerated bool   `json:"isGenerated"`
	} `json:"sources"`
	Dependencies []struct {
		ID string `json:"id"`
	} `json:"dependencies"`
}

func readJSON(p string, v any) error {
	raw, err := os.ReadFile(p)
	if err != nil {
		return err
	}
	return json.Unmarshal(raw, v)
}

// LoadCodemodel reads the CMake file-API codemodel-v2 reply of a configured build tree.
func LoadCodemodel(buildDir string) (map[string]*cmTarget, error) {
	reply := filepath.Join(buildDir, ".cmake", "api", "v1", "reply")
	idx, _ := filepath.Glob(filepath.Join(reply, "index-*.json"))
	if len(idx) == 0 {
		return nil, fmt.Errorf("no CMake file-API reply in %s (configure first)", reply)
	}
	sort.Strings(idx)
	var index cmIndex
	if err := readJSON(idx[len(idx)-1], &index); err != nil {
		return nil, err
	}
	var ref cmRef
	if raw, ok := index.Reply["codemodel-v2"]; !ok || json.Unmarshal(raw, &ref) != nil || ref.JSONFile == "" {
		return nil, fmt.Errorf("no codemodel-v2 reply (the build tree did not request it)")
	}
	var cm cmCodemodel
	if err := readJSON(filepath.Join(reply, ref.JSONFile), &cm); err != nil {
		return nil, err
	}
	if len(cm.Configurations) == 0 {
		return nil, fmt.Errorf("codemodel has no configuration")
	}
	targets := map[string]*cmTarget{}
	for _, t := range cm.Configurations[0].Targets {
		var tj cmTarget
		if err := readJSON(filepath.Join(reply, t.JSONFile), &tj); err != nil {
			return nil, err
		}
		targets[tj.ID] = &tj
	}
	return targets, nil
}

// CheckCMakeGraph enforces the packaging graph on real CMake targets: layer direction of build
// dependencies, no shipping target depending on a test/tooling target or compiling fixture sources, and
// isolated output directories (ship/ versus test/).
func CheckCMakeGraph(targets map[string]*cmTarget, p *Policy, links directCMakeLinks) *Report {
	r := &Report{}
	layerOf := func(t *cmTarget) *Layer {
		src := strings.TrimPrefix(t.Paths.Source, "./")
		if src == "." || src == "" {
			return nil
		}
		return p.LayerOf(src + "/")
	}
	layers := make(map[string]*Layer, len(targets))
	for _, t := range targets {
		if t.Type != "UTILITY" && !contains(p.CMakeNeutralTargets, t.Name) {
			layers[t.Name] = layerOf(t)
		}
	}
	allowed := func(from, to string) bool {
		return layers[from] != nil && layers[to] != nil && p.EdgeAllowed(layers[from], layers[to])
	}
	ids := make([]string, 0, len(targets))
	for id := range targets {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	for _, id := range ids {
		t := targets[id]
		if t.Type == "UTILITY" || contains(p.CMakeNeutralTargets, t.Name) {
			continue
		}
		from := layerOf(t)
		if from == nil {
			r.Add("unclassified-target", t.Name, "declared in %q outside every layer", t.Paths.Source)
			continue
		}
		shipping := !from.NonShipping
		for _, d := range t.Dependencies {
			dt := targets[d.ID]
			if dt == nil || dt.Type == "UTILITY" || contains(p.CMakeNeutralTargets, dt.Name) {
				continue
			}
			to := layerOf(dt)
			if to == nil {
				r.Add("unclassified-target", dt.Name, "dependency of %s outside every layer", t.Name)
				continue
			}
			if shipping && to.NonShipping {
				r.Add("shipping-depends-on-test", t.Name, "links %s (%s)", dt.Name, to.ID)
			} else if !p.EdgeAllowed(from, to) && !links.allowedIndirect(t.Name, dt.Name, allowed) {
				r.Add("forbidden-dependency", t.Name, "%s -> %s (%s)", from.ID, to.ID, dt.Name)
			}
		}
		if shipping {
			for _, s := range t.Sources {
				sp := filepath.ToSlash(s.Path)
				if s.IsGenerated || path.IsAbs(sp) || filepath.IsAbs(s.Path) {
					continue
				}
				sl := p.LayerOf(sp)
				if (sl != nil && sl.NonShipping) || hasSegment(sp, p.FixtureDirNames) {
					r.Add("fixture-in-shipping-target", t.Name, "compiles %s", sp)
				}
			}
		}
		want := "test/"
		if shipping {
			want = "ship/"
		}
		for _, a := range t.Artifacts {
			ap := filepath.ToSlash(a.Path)
			if strings.HasSuffix(ap, ".pdb") {
				continue
			}
			if !strings.HasPrefix(ap, want) {
				r.Add("output-not-isolated", t.Name, "artifact %s outside %s", ap, want)
			}
		}
	}
	return r
}
