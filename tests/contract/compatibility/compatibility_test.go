package compatibility

import (
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var (
	dir        = filepath.Join("..", "..", "..", "contracts", "compatibility")
	runtimeHdr = filepath.Join("..", "..", "..", "contracts", "runtime", "include", "motchi", "runtime_v1.h")
)

func parse(t *testing.T, name string) map[string]any {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(dir, name))
	if err != nil {
		t.Fatal(err)
	}
	v, err := strictjson.Parse(raw, 1<<16, 8)
	if err != nil {
		t.Fatalf("%s: %v", name, err)
	}
	return v.(map[string]any)
}

func list(v any) []string {
	var out []string
	for _, e := range v.([]any) {
		out = append(out, e.(string))
	}
	return out
}

func loadAllowed(t *testing.T) Allowed {
	m := parse(t, "allowed-values-v1.json")
	if m["namespace"] != "motchi.v1" {
		t.Fatalf("namespace %v", m["namespace"])
	}
	return Allowed{
		Environments: list(m["environments"]), Products: list(m["products"]), ArtifactKinds: list(m["artifact_kinds"]),
		Platforms: list(m["platforms"]), Channels: list(m["channels"]), Profiles: list(m["profiles"]),
		ProfileStatuses: list(m["profile_statuses"]), HostCapabilities: list(m["host_capabilities"]),
	}
}

func TestTargetCustomCorpus(t *testing.T) {
	al := loadAllowed(t)
	strictjson.RunCorpus(t, filepath.Join(dir, "fixtures", "target-custom"), func(raw []byte) error {
		_, err := ValidateCustom(raw, al)
		return err
	})
}

func same(a, b []string) bool {
	a, b = append([]string(nil), a...), append([]string(nil), b...)
	sort.Strings(a)
	sort.Strings(b)
	return strings.Join(a, "|") == strings.Join(b, "|")
}

func enumOf(t *testing.T, props map[string]any, key string) []string {
	p := props[key].(map[string]any)
	if c, ok := p["const"]; ok {
		return []string{c.(string)}
	}
	if items, ok := p["items"]; ok {
		return list(items.(map[string]any)["enum"])
	}
	return list(p["enum"])
}

// The schema draws every enumerated value from the single allowed-value namespace.
func TestSchemaUsesAllowedNamespace(t *testing.T) {
	al := loadAllowed(t)
	props := parse(t, "target-custom-v1.schema.json")["properties"].(map[string]any)
	for key, want := range map[string][]string{
		"environment": al.Environments, "product": al.Products, "artifactKind": al.ArtifactKinds,
		"platform": al.Platforms, "channel": al.Channels, "profiles": al.Profiles,
	} {
		if got := enumOf(t, props, key); !same(got, want) {
			t.Errorf("schema %s = %v, allowed namespace %v", key, got, want)
		}
	}
}

// Host capability names follow the Runtime V1 host capability bits in order.
func TestHostCapabilitiesMatchRuntimeV1(t *testing.T) {
	al := loadAllowed(t)
	raw, err := os.ReadFile(runtimeHdr)
	if err != nil {
		t.Fatal(err)
	}
	re := regexp.MustCompile(`(?m)^#define MOTCHI_RT_HOST_CAP_([A-Z_]+) \(1ull << ([0-9]+)\)`)
	var names []string
	for i, m := range re.FindAllStringSubmatch(string(raw), -1) {
		if m[2] != strconv.Itoa(i) {
			t.Fatalf("host capability bits are not consecutive at %s", m[1])
		}
		names = append(names, strings.ToLower(m[1]))
	}
	if strings.Join(names, ",") != strings.Join(al.HostCapabilities, ",") {
		t.Fatalf("allowed host_capabilities %v, Runtime V1 bits %v", al.HostCapabilities, names)
	}
}

func TestProfileRegistry(t *testing.T) {
	al := loadAllowed(t)
	m := parse(t, "profiles-v1.json")
	profiles := m["profiles"].([]any)
	if len(profiles) != len(al.Profiles) {
		t.Fatalf("registry has %d profiles, namespace %d", len(profiles), len(al.Profiles))
	}
	binding := []string{"surface_events", "non_reentrant_events", "stop_before_surface_destroy", "no_unload_while_active"}
	for _, p := range profiles {
		pm, err := strictjson.Object(p, "profile", []string{"id", "runtimeProfileId", "status", "platform", "os",
			"runtimeAbi", "requiredHostCapabilities", "frameSamples", "note"})
		if err != nil {
			t.Fatal(err)
		}
		if _, err := strictjson.Enum(pm["id"], "id", al.Profiles); err != nil {
			t.Error(err)
		}
		if _, err := strictjson.Enum(pm["status"], "status", al.ProfileStatuses); err != nil {
			t.Error(err)
		}
		if _, err := strictjson.Enum(pm["platform"], "platform", al.Platforms); err != nil {
			t.Error(err)
		}
		if id, err := strictjson.Int(pm["runtimeProfileId"], "runtimeProfileId", 1, 0x0FFF); err != nil || id != 1 {
			t.Errorf("runtimeProfileId must be MOTCHI_RT_PROFILE_STANDALONE_DEV (1): %v %v", id, err)
		}
		caps, err := stringList(pm["requiredHostCapabilities"], "requiredHostCapabilities", 1, 8, al.HostCapabilities)
		if err != nil {
			t.Fatal(err)
		}
		for _, b := range binding {
			found := false
			for _, c := range caps {
				found = found || c == b
			}
			if !found {
				t.Errorf("profile %v does not require binding capability %s", pm["id"], b)
			}
		}
		if pm["frameSamples"] != "synthetic" {
			t.Errorf("standalone profile must declare synthetic frame samples")
		}
	}
}

func TestCompatibleSelection(t *testing.T) {
	al := loadAllowed(t)
	raw, err := os.ReadFile(filepath.Join(dir, "fixtures", "target-custom", "valid", "dev-test-environment.json"))
	if err != nil {
		t.Fatal(err)
	}
	c, err := ValidateCustom(raw, al)
	if err != nil {
		t.Fatal(err)
	}
	ok := Host{Profile: "standalone-dev-windows-x64", AbiMinor: 0, OsBuild: 26100}
	if !Compatible(c, ok) {
		t.Errorf("expected compatible")
	}
	newer := ok
	newer.AbiMinor = 4 // a newer host negotiates down to the target's minor
	if !Compatible(c, newer) {
		t.Errorf("newer host minor must remain compatible")
	}
	for name, h := range map[string]Host{
		"unknown profile": {Profile: "minecraft-26.3-windows-x64", AbiMinor: 0, OsBuild: 26100},
		"old os":          {Profile: ok.Profile, AbiMinor: 0, OsBuild: 19045},
	} {
		if Compatible(c, h) {
			t.Errorf("%s: expected incompatible", name)
		}
	}
	c.MinMinor = 2
	if Compatible(c, ok) {
		t.Errorf("host minor below target minMinor must be incompatible")
	}
}
