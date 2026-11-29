package strictjson

import (
	"os"
	"path/filepath"
	"sort"
	"strings"
	"testing"
)

// RunCorpus checks a valid/invalid fixture corpus: every dir/valid/*.json must validate, and every
// dir/invalid/<rule>--<description>.json must fail with exactly <rule>. An empty side fails the test, so
// a corpus cannot silently disappear.
func RunCorpus(t *testing.T, dir string, validate func([]byte) error) {
	t.Helper()
	for _, side := range []string{"valid", "invalid"} {
		files, err := filepath.Glob(filepath.Join(dir, side, "*.json"))
		if err != nil {
			t.Fatal(err)
		}
		sort.Strings(files)
		if len(files) == 0 {
			t.Fatalf("no %s fixtures in %s", side, dir)
		}
		for _, f := range files {
			name := filepath.Base(f)
			raw, err := os.ReadFile(f)
			if err != nil {
				t.Fatal(err)
			}
			err = validate(raw)
			if side == "valid" {
				if err != nil {
					t.Errorf("%s/%s: unexpected rejection: %v", side, name, err)
				}
				continue
			}
			want, _, ok := strings.Cut(strings.TrimSuffix(name, ".json"), "--")
			if !ok {
				t.Errorf("%s: invalid fixture name must be <rule>--<description>.json", name)
				continue
			}
			if err == nil {
				t.Errorf("%s/%s: accepted, want %s", side, name, want)
			} else if got := Rule(err); got != want {
				t.Errorf("%s/%s: rejected with %s (%v), want %s", side, name, got, err, want)
			}
		}
	}
}
