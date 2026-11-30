package release_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

type fixedClock struct{ t time.Time }

func (c *fixedClock) Now() time.Time { return c.t }

func customJSON() []byte {
	return []byte(`{"schema":1,"environment":"test","product":"motchi","artifactKind":"standalone-runtime-exe","displayVersion":"1.2.3","platform":"windows-x64","runtimeAbi":{"major":1,"minMinor":0,"maxMinor":0},"profiles":["standalone-dev-windows-x64"],"compatibility":{"minOsBuild":22000},"channel":"dev","promotionOrdinal":1,"sourceCommit":"0123456789abcdef0123456789abcdef01234567"}`)
}

func identity() policy.TargetIdentity {
	return policy.TargetIdentity{SHA256: strings.Repeat("a", 64), Name: strings.Repeat("a", 64) + ".exe", Length: 100}
}

func host() policy.Host {
	return policy.Host{Environment: policy.Test, Channel: policy.Dev, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 0}
}

func TestValidateTargetStrictContract(t *testing.T) {
	got, err := policy.ValidateTarget(customJSON(), identity(), host())
	if err != nil || got.Promotion != 1 {
		t.Fatalf("valid signed custom values rejected: %+v, %v", got, err)
	}
	cases := []struct {
		name   string
		raw    []byte
		target policy.TargetIdentity
		h      policy.Host
	}{
		{"wrong environment", customJSON(), identity(), policy.Host{Environment: policy.Staging, Channel: policy.Dev, Profile: host().Profile, OSBuild: 22631, ABIMajor: 1}},
		{"unknown field", append(customJSON()[:len(customJSON())-1], []byte(`,"extra":true}`)...), identity(), host()},
		{"schema alias", []byte(strings.Replace(string(customJSON()), `"schema"`, `"Schema"`, 1)), identity(), host()},
		{"runtime ABI alias", []byte(strings.Replace(string(customJSON()), `"minMinor"`, `"MinMinor"`, 1)), identity(), host()},
		{"missing ABI minimum", []byte(strings.Replace(string(customJSON()), `"minMinor":0,`, "", 1)), identity(), host()},
		{"missing ABI maximum", []byte(strings.Replace(string(customJSON()), `,"maxMinor":0`, "", 1)), identity(), host()},
		{"null ABI minimum", []byte(strings.Replace(string(customJSON()), `"minMinor":0`, `"minMinor":null`, 1)), identity(), host()},
		{"duplicate field", []byte(strings.Replace(string(customJSON()), `"schema":1`, `"schema":1,"schema":1`, 1)), identity(), host()},
		{"wrong role", customJSON(), identity(), policy.Host{Environment: policy.Test, Channel: policy.Stable, Profile: host().Profile, OSBuild: 22631, ABIMajor: 1}},
		{"artifact name mismatch", customJSON(), policy.TargetIdentity{SHA256: strings.Repeat("b", 64), Name: strings.Repeat("a", 64) + ".exe", Length: 100}, host()},
		{"oversized artifact", customJSON(), policy.TargetIdentity{SHA256: identity().SHA256, Name: identity().Name, Length: policy.MaxArtifactBytes + 1}, host()},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := policy.ValidateTarget(tc.raw, tc.target, tc.h); !errors.Is(err, policy.ErrInvalid) {
				t.Fatalf("want ErrInvalid, got %v", err)
			}
		})
	}
}

func TestCheckedInCustomFixtures(t *testing.T) {
	valid, err := os.ReadFile("testdata/target-custom-valid.json")
	if err != nil {
		t.Fatal(err)
	}
	if _, err = policy.ValidateTarget(valid, identity(), host()); err != nil {
		t.Fatalf("valid custom fixture rejected: %v", err)
	}
	wrongEnvironment, err := os.ReadFile("testdata/target-custom-wrong-environment.json")
	if err != nil {
		t.Fatal(err)
	}
	if _, err = policy.ValidateTarget(wrongEnvironment, identity(), host()); !errors.Is(err, policy.ErrInvalid) {
		t.Fatalf("wrong-environment fixture accepted: %v", err)
	}
}

func fixture(t *testing.T, path string) []byte {
	t.Helper()
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return raw
}

func TestFrozenCompatibilityCorpus(t *testing.T) {
	base := filepath.Join("..", "..", "..", "contracts", "compatibility", "fixtures", "target-custom")
	for _, dir := range []string{"valid", "invalid"} {
		entries, err := os.ReadDir(filepath.Join(base, dir))
		if err != nil || len(entries) == 0 {
			t.Fatalf("empty %s corpus: %v", dir, err)
		}
		for _, entry := range entries {
			t.Run(dir+"/"+entry.Name(), func(t *testing.T) {
				h := host()
				h.ABIMinor = 15
				if strings.HasPrefix(entry.Name(), "stable-") {
					h.Environment, h.Channel = policy.Staging, policy.Stable
				}
				_, err := policy.ValidateTarget(fixture(t, filepath.Join(base, dir, entry.Name())), identity(), h)
				if dir == "valid" && err != nil || dir == "invalid" && !errors.Is(err, policy.ErrInvalid) {
					t.Fatalf("fixture outcome: %v", err)
				}
			})
		}
	}
}

func TestFrozenAssignmentTargetIdentities(t *testing.T) {
	base := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "assignment")
	for _, tc := range []struct {
		dir, file string
		valid     bool
	}{
		{"valid", "dev-automation.json", true},
		{"valid", "beta-owner-approved.json", true},
		{"invalid", "invalid_value--target-name-digest-mismatch.json", false},
	} {
		t.Run(tc.file, func(t *testing.T) {
			var a struct {
				Target  policy.TargetIdentity
				Channel policy.Channel
			}
			must(t, json.Unmarshal(fixture(t, filepath.Join(base, tc.dir, tc.file)), &a))
			h := host()
			h.Channel = a.Channel
			raw := strings.Replace(string(customJSON()), `"channel":"dev"`, `"channel":"`+string(a.Channel)+`"`, 1)
			_, err := policy.ValidateTarget([]byte(raw), a.Target, h)
			if tc.valid && err != nil || !tc.valid && !errors.Is(err, policy.ErrInvalid) {
				t.Fatalf("assignment identity outcome: %v", err)
			}
		})
	}
}

func TestFrozenArtifactRecordsCannotActAsTargetCustom(t *testing.T) {
	base := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures")
	seen := 0
	err := filepath.WalkDir(base, func(path string, entry fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if entry.IsDir() || filepath.Ext(path) != ".json" {
			return nil
		}
		seen++
		t.Run(filepath.ToSlash(strings.TrimPrefix(path, base+string(filepath.Separator))), func(t *testing.T) {
			if _, err := policy.ValidateTarget(fixture(t, path), identity(), host()); !errors.Is(err, policy.ErrInvalid) {
				t.Fatalf("artifact-contract record used as target custom: %v", err)
			}
		})
		return nil
	})
	must(t, err)
	if seen == 0 {
		t.Fatal("artifact corpus missing")
	}
}

const qaSkew = 5 * time.Minute

var qaNow = time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)

func newStore(t *testing.T) (policy.Store, *fixedClock) {
	t.Helper()
	c := &fixedClock{t: qaNow}
	return policy.Store{Path: filepath.Join(t.TempDir(), "trust", "state.json"), Clock: c,
		ClockPolicy: policy.ClockPolicy{Earliest: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC),
			Latest: time.Date(2035, 1, 1, 0, 0, 0, 0, time.UTC), MaxRegression: qaSkew},
		Timeout: 20 * time.Second}, c
}

func must(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func enrolledRoot() policy.MetadataIdentity {
	return roleIdentity("root", 1)
}

func enroll(t *testing.T, s policy.Store) {
	t.Helper()
	must(t, s.Enroll(context.Background(), policy.Test, enrolledRoot()))
}

func roleIdentity(role string, version int64) policy.MetadataIdentity {
	return policy.MetadataIdentity{Version: version, SHA256: policy.Digest([]byte(role)), Length: int64(len(role))}
}

func roles(v int64) policy.RoleFloors {
	return policy.RoleFloors{Root: enrolledRoot(), Timestamp: roleIdentity("timestamp", v),
		Snapshot: roleIdentity("snapshot", v), Targets: roleIdentity("targets", v), Channel: roleIdentity("dev", v)}
}

func custom(t *testing.T) policy.TargetCustom {
	t.Helper()
	c, err := policy.ValidateTarget(customJSON(), identity(), host())
	must(t, err)
	return c
}

func accept(s policy.Store, r policy.RoleFloors, target policy.TargetIdentity, c policy.TargetCustom) error {
	return s.Accept(context.Background(), policy.Test, r, target, c, qaNow.Add(time.Hour))
}

func unchanged(t *testing.T, s policy.Store, before []byte) {
	t.Helper()
	if got := fixture(t, s.Path); !bytes.Equal(got, before) {
		t.Fatal("rejection altered state bytes")
	}
}

func TestStoreRejectsEquivocationAndWrongRoot(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	if err := s.Enroll(context.Background(), policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrStateExists) {
		t.Fatalf("second enrollment: %v", err)
	}
	c := custom(t)
	r := roles(2)
	must(t, accept(s, r, identity(), c))
	must(t, accept(s, r, identity(), c))
	before := fixture(t, s.Path)
	for _, tc := range []struct {
		name   string
		change func(*policy.RoleFloors, *policy.TargetIdentity, *policy.TargetCustom)
		want   error
	}{
		{"root fingerprint", func(r *policy.RoleFloors, _ *policy.TargetIdentity, _ *policy.TargetCustom) {
			r.Root.SHA256 = policy.Digest([]byte("other root"))
		}, policy.ErrRollback},
		{"root length", func(r *policy.RoleFloors, _ *policy.TargetIdentity, _ *policy.TargetCustom) { r.Root.Length++ }, policy.ErrRollback},
		{"timestamp digest", func(r *policy.RoleFloors, _ *policy.TargetIdentity, _ *policy.TargetCustom) {
			r.Timestamp.SHA256 = r.Snapshot.SHA256
		}, policy.ErrRollback},
		{"snapshot length", func(r *policy.RoleFloors, _ *policy.TargetIdentity, _ *policy.TargetCustom) { r.Snapshot.Length++ }, policy.ErrRollback},
		{"targets digest across channels", func(r *policy.RoleFloors, _ *policy.TargetIdentity, c *policy.TargetCustom) {
			r.Targets.SHA256 = r.Snapshot.SHA256
			c.Channel = policy.Beta
		}, policy.ErrRollback},
		{"delegated metadata length", func(r *policy.RoleFloors, _ *policy.TargetIdentity, _ *policy.TargetCustom) { r.Channel.Length++ }, policy.ErrRollback},
		{"artifact length", func(_ *policy.RoleFloors, a *policy.TargetIdentity, _ *policy.TargetCustom) { a.Length++ }, policy.ErrRollback},
		{"artifact name", func(_ *policy.RoleFloors, a *policy.TargetIdentity, _ *policy.TargetCustom) { a.Name += ".changed" }, policy.ErrRollback},
		{"artifact digest", func(_ *policy.RoleFloors, a *policy.TargetIdentity, _ *policy.TargetCustom) {
			a.SHA256 = strings.Repeat("c", 64)
			a.Name = a.SHA256 + ".exe"
		}, policy.ErrRollback},
		{"unknown profile", func(_ *policy.RoleFloors, _ *policy.TargetIdentity, c *policy.TargetCustom) {
			c.Profiles = []string{"unknown"}
		}, policy.ErrInvalid},
	} {
		t.Run(tc.name, func(t *testing.T) {
			roles, artifact, target := r, identity(), c
			tc.change(&roles, &artifact, &target)
			if err := accept(s, roles, artifact, target); !errors.Is(err, tc.want) {
				t.Fatalf("want %v, got %v", tc.want, err)
			}
			unchanged(t, s, before)
		})
	}
	next := roleIdentity("root-2", 2)
	must(t, s.RotateRoot(context.Background(), policy.Test, enrolledRoot(), next))
	before = fixture(t, s.Path)
	if err := accept(s, r, identity(), c); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("old enrolled root accepted: %v", err)
	}
	unchanged(t, s, before)
	if err := s.RotateRoot(context.Background(), policy.Test, next, roleIdentity("root-4", 4)); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("root rotation skipped a version: %v", err)
	}
	r.Root = next
	must(t, accept(s, r, identity(), c))
	st, err := s.Snapshot(context.Background())
	must(t, err)
	if st.Root != next || st.Accepted[policy.Dev].Roles != r {
		t.Fatalf("rotated identity/floors missing: %+v", st)
	}
}

func TestStoreMonotonicUnderContention(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	const count = 16
	type result struct {
		version int64
		err     error
	}
	start := make(chan struct{})
	done := make(chan result, count)
	c := custom(t)
	for i := int64(1); i <= count; i++ {
		go func() {
			local := c
			local.Promotion = i
			<-start
			done <- result{i, accept(s, roles(i), identity(), local)}
		}()
	}
	close(start)
	for range count {
		r := <-done
		if r.err != nil && (r.version == count || !errors.Is(r.err, policy.ErrRollback)) {
			t.Fatalf("update %d: %v", r.version, r.err)
		}
	}
	st, err := s.Snapshot(context.Background())
	must(t, err)
	final := st.Accepted[policy.Dev]
	if final.Promotion != count || final.Roles != roles(count) || final.Target != identity() {
		t.Fatalf("wrong final floors: %+v", final)
	}
	before := fixture(t, s.Path)
	if err := accept(s, roles(count+1), identity(), c); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("new metadata reauthorized lower ordinal: %v", err)
	}
	c.Promotion = count + 1
	if err := accept(s, roles(count-1), identity(), c); !errors.Is(err, policy.ErrRollback) {
		t.Fatalf("new ordinal reauthorized lower metadata: %v", err)
	}
	unchanged(t, s, before)
}

type clockFunc func() time.Time

func (c clockFunc) Now() time.Time { return c() }

func TestStoreCancellationAndExpiryBeforeCommit(t *testing.T) {
	s, _ := newStore(t)
	c := custom(t)
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := s.Enroll(ctx, policy.Test, enrolledRoot()); !errors.Is(err, context.Canceled) {
		t.Fatalf("uncontended canceled enrollment: %v", err)
	}
	if _, err := os.Stat(filepath.Dir(s.Path)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("cancelled before admission acquired storage: %v", err)
	}
	enroll(t, s)
	before := fixture(t, s.Path)
	if err := s.Accept(ctx, policy.Test, roles(1), identity(), c, qaNow.Add(time.Second)); !errors.Is(err, context.Canceled) {
		t.Fatalf("uncontended canceled acceptance: %v", err)
	}
	unchanged(t, s, before)

	for _, tc := range []struct {
		name           string
		cancel, expire bool
		want           error
	}{
		{"cancel after flush", true, false, context.Canceled},
		{"expiry after flush", false, true, policy.ErrExpired},
		{"timeout during transaction", false, false, policy.ErrStateTimeout},
	} {
		t.Run(tc.name, func(t *testing.T) {
			s := s
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			calls := 0
			s.Clock = clockFunc(func() time.Time {
				calls++
				if calls == 2 {
					switch {
					case tc.cancel:
						cancel()
					case tc.expire:
						return qaNow.Add(time.Second)
					default:
						<-time.After(350 * time.Millisecond)
					}
				}
				return qaNow
			})
			if tc.want == policy.ErrStateTimeout {
				s.Timeout = 250 * time.Millisecond
			}
			if err := s.Accept(ctx, policy.Test, roles(1), identity(), c, qaNow.Add(time.Second)); !errors.Is(err, tc.want) || tc.want != policy.ErrStateTimeout && calls != 2 {
				t.Fatalf("publication checkpoint calls=%d, want %v, got %v", calls, tc.want, err)
			}
			unchanged(t, s, before)
		})
	}
}

func TestStoreClockAndExpiryBoundaries(t *testing.T) {
	s, clock := newStore(t)
	unset := s
	unset.ClockPolicy = policy.ClockPolicy{}
	if err := unset.Enroll(context.Background(), policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrClock) {
		t.Fatalf("missing clock policy accepted: %v", err)
	}
	for _, now := range []time.Time{{}, time.Unix(1, 0), s.ClockPolicy.Latest.Add(time.Nanosecond)} {
		clock.t = now
		if err := s.Enroll(context.Background(), policy.Test, enrolledRoot()); !errors.Is(err, policy.ErrClock) {
			t.Fatalf("implausible clock enrolled: %v", err)
		}
		if _, err := os.Stat(s.Path); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("invalid clock published state: %v", err)
		}
	}
	clock.t = qaNow
	enroll(t, s)
	c := custom(t)
	clock.t = qaNow.Add(-qaSkew)
	must(t, s.Accept(context.Background(), policy.Test, roles(1), identity(), c, qaNow.Add(time.Nanosecond)))
	before := fixture(t, s.Path)
	if err := s.Accept(context.Background(), policy.Test, roles(2), identity(), c, qaNow); !errors.Is(err, policy.ErrExpired) {
		t.Fatalf("allowed skew extended expiry at equality: %v", err)
	}
	clock.t = clock.t.Add(-time.Nanosecond)
	if err := accept(s, roles(2), identity(), c); !errors.Is(err, policy.ErrClock) {
		t.Fatalf("out-of-window skew accepted: %v", err)
	}
	unchanged(t, s, before)
}

func TestStateRejectsInvalidPersistedInvariants(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	must(t, accept(s, roles(1), identity(), custom(t)))
	b := fixture(t, s.Path)
	for _, tc := range []struct{ name, old, next string }{
		{"schema alias", `"schema":2`, `"Schema":2`},
		{"duplicate schema", `"schema":2`, `"schema":2,"schema":2`},
		{"unknown state field", `"schema":2`, `"schema":2,"unexpected":true`},
		{"root version too large", `"version":1`, `"version":9007199254740992`},
		{"ordinal too large", `"promotionOrdinal":1`, `"promotionOrdinal":9007199254740992`},
		{"artifact length too large", `"length":100`, `"length":134217729`},
		{"artifact name wrong", `"name":"` + identity().Name + `"`, `"name":"other.exe"`},
		{"root identity differs", `"sha256":"` + enrolledRoot().SHA256 + `"`, `"sha256":"` + strings.Repeat("b", 64) + `"`},
		{"accepted before plausible time", `"acceptedAtUnixNano":` + strconv.FormatInt(qaNow.UnixNano(), 10), `"acceptedAtUnixNano":1`},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if !bytes.Contains(b, []byte(tc.old)) {
				t.Fatalf("invalid test input: %q", tc.old)
			}
			must(t, os.WriteFile(s.Path, bytes.Replace(b, []byte(tc.old), []byte(tc.next), 1), 0600))
			if _, err := s.Snapshot(context.Background()); !errors.Is(err, policy.ErrStateCorrupt) || strings.Contains(err.Error(), s.Path) {
				t.Fatalf("invalid state or path disclosure: %v", err)
			}
		})
	}
	f, err := os.OpenFile(s.Path, os.O_WRONLY, 0600)
	must(t, err)
	must(t, f.Truncate(2<<20))
	must(t, f.Close())
	if _, err := s.Snapshot(context.Background()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("oversize state accepted: %v", err)
	}
}

func TestStateRejectsHardlinkAndNonRegularPath(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	other := filepath.Join(t.TempDir(), "other.json")
	must(t, os.Link(s.Path, other))
	if _, err := s.Snapshot(context.Background()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("hard-linked state accepted: %v", err)
	}
	must(t, os.Remove(other))
	must(t, os.Remove(s.Path))
	must(t, os.Mkdir(s.Path, 0700))
	if _, err := s.Snapshot(context.Background()); !errors.Is(err, policy.ErrStateCorrupt) {
		t.Fatalf("nonregular state accepted: %v", err)
	}
}
