package native_state

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

const maxRecord = 64 * 1024

var digestRE = regexp.MustCompile(`^[0-9a-f]{64}$`)

type clockBounds struct {
	earliest int64
	latest   int64
}

func testClockBounds() clockBounds {
	return clockBounds{
		earliest: time.Date(2020, 1, 1, 0, 0, 0, 0, time.UTC).UnixNano(),
		latest:   time.Date(2035, 1, 1, 0, 0, 0, 0, time.UTC).UnixNano(),
	}
}

func validate(raw []byte, clock clockBounds) error {
	v, err := strictjson.Parse(raw, maxRecord, 8)
	if err != nil {
		return err
	}
	canonical, err := canonicalJSON(v)
	if err != nil || !bytes.Equal(raw, canonical) {
		return strictjson.Fail("noncanonical", "record bytes are not canonical JSON")
	}
	root, err := object(v, "state", "accepted", "applicability", "environment", "lastTrustedUnixNano", "root", "schema")
	if err != nil {
		return err
	}
	schema, err := integer(root["schema"], "schema", 0, 1<<53-1)
	if err != nil {
		return err
	}
	if schema != 1 {
		return invalid("wrong_version", "schema is not V1")
	}
	environment, err := stringValue(root["environment"], "environment", 16)
	if err != nil {
		return err
	}
	if !oneOf(environment, "local", "test", "staging", "production") {
		return invalid("wrong_environment", "unsupported environment")
	}
	if environment != "test" {
		return invalid("wrong_environment", "fixture store is bound to test")
	}
	last, err := integer(root["lastTrustedUnixNano"], "lastTrustedUnixNano", 1, 1<<63-1)
	if err != nil {
		return err
	}
	if last < clock.earliest || last > clock.latest {
		return invalid("invalid_value", "lastTrustedUnixNano outside configured clock bounds")
	}
	rootID, err := metadata(root["root"], "root", 512000)
	if err != nil {
		return err
	}
	accepted, err := object(root["accepted"], "accepted", "")
	if err != nil {
		return err
	}
	applicability, err := object(root["applicability"], "applicability", "")
	if err != nil {
		return err
	}
	if len(accepted) > 3 || len(applicability) > 3 {
		return invalid("inconsistent_relationship", "more than three channels")
	}
	for channel, rawAccepted := range accepted {
		if !oneOf(channel, "stable", "beta", "dev") {
			return invalid("invalid_value", "unknown channel key")
		}
		a, err := object(rawAccepted, "accepted."+channel, "acceptedAtUnixNano", "channel", "promotionOrdinal", "roles", "target")
		if err != nil {
			return err
		}
		if a["channel"] != channel {
			return invalid("inconsistent_relationship", "accepted channel key mismatch")
		}
		ordinal, err := integer(a["promotionOrdinal"], "promotionOrdinal", 1, 1<<53-1)
		if err != nil {
			return err
		}
		acceptedAt, err := integer(a["acceptedAtUnixNano"], "acceptedAtUnixNano", 1, 1<<63-1)
		if err != nil {
			return err
		}
		if acceptedAt > last {
			return invalid("inconsistent_relationship", "accepted time exceeds time floor")
		}
		if acceptedAt < clock.earliest || acceptedAt > clock.latest {
			return invalid("invalid_value", "acceptedAtUnixNano outside configured clock bounds")
		}
		targetID, err := target(a["target"])
		if err != nil {
			return err
		}
		roles, err := object(a["roles"], "roles", "channel", "root", "snapshot", "targets", "timestamp")
		if err != nil {
			return err
		}
		for role, max := range map[string]int64{"root": 512000, "timestamp": 16384, "snapshot": 2000000, "targets": 5000000, "channel": 5000000} {
			id, err := metadata(roles[role], "roles."+role, max)
			if err != nil {
				return err
			}
			if role == "root" && !identityNotAhead(rootID, id) {
				return invalid("inconsistent_relationship", "role root is ahead of enrolled root")
			}
		}
		for otherChannel, rawOther := range accepted {
			if otherChannel == channel {
				continue
			}
			other, err := object(rawOther, "accepted."+otherChannel, "acceptedAtUnixNano", "channel", "promotionOrdinal", "roles", "target")
			if err != nil {
				return err
			}
			otherRoles, err := object(other["roles"], "roles", "channel", "root", "snapshot", "targets", "timestamp")
			if err != nil {
				return err
			}
			ahead, behind := true, true
			for _, role := range []string{"root", "timestamp", "snapshot", "targets"} {
				left, err := metadata(roles[role], "roles."+role, map[string]int64{"root": 512000, "timestamp": 16384, "snapshot": 2000000, "targets": 5000000}[role])
				if err != nil {
					return err
				}
				right, err := metadata(otherRoles[role], "roles."+role, map[string]int64{"root": 512000, "timestamp": 16384, "snapshot": 2000000, "targets": 5000000}[role])
				if err != nil {
					return err
				}
				lv, rv := left["version"].(int64), right["version"].(int64)
				if lv == rv && !sameIdentity(left, right) {
					return invalid("inconsistent_relationship", "equal shared role version identity differs")
				}
				if lv < rv {
					ahead = false
				}
				if lv > rv {
					behind = false
				}
			}
			if !ahead && !behind {
				return invalid("inconsistent_relationship", "shared role floors are not comparable")
			}
		}
		_ = ordinal
		_ = targetID
	}
	for channel, rawApp := range applicability {
		if !oneOf(channel, "stable", "beta", "dev") {
			return invalid("invalid_value", "unknown applicability channel")
		}
		acceptedRaw, ok := accepted[channel]
		if !ok {
			return invalid("inconsistent_relationship", "applicability without accepted record")
		}
		a, err := object(rawApp, "applicability."+channel, "applicabilityExpiresAt", "assignmentTarget", "channelRole", "promotionOrdinal", "target")
		if err != nil {
			return err
		}
		accepted, err := object(acceptedRaw, "accepted."+channel, "acceptedAtUnixNano", "channel", "promotionOrdinal", "roles", "target")
		if err != nil {
			return err
		}
		ordinal, err := integer(a["promotionOrdinal"], "applicability.promotionOrdinal", 1, 1<<53-1)
		if err != nil {
			return err
		}
		acceptedOrdinal, err := integer(accepted["promotionOrdinal"], "accepted.promotionOrdinal", 1, 1<<53-1)
		if err != nil {
			return err
		}
		if ordinal > acceptedOrdinal {
			return invalid("inconsistent_relationship", "applicability ordinal is ahead")
		}
		appTarget, err := target(a["target"])
		if err != nil {
			return err
		}
		acceptedTarget, err := target(accepted["target"])
		if err != nil {
			return err
		}
		assignment, err := assignmentIdentity(a["assignmentTarget"])
		if err != nil {
			return err
		}
		if assignment["name"] != channel+"/"+appTarget["name"].(string)+".assignment.json" {
			return invalid("inconsistent_relationship", "assignment name is not bound to target")
		}
		channelRole, err := metadata(a["channelRole"], "channelRole", 5000000)
		if err != nil {
			return err
		}
		roles, err := object(accepted["roles"], "roles", "channel", "root", "snapshot", "targets", "timestamp")
		if err != nil {
			return err
		}
		acceptedChannelRole, err := metadata(roles["channel"], "roles.channel", 5000000)
		if err != nil {
			return err
		}
		if ordinal == acceptedOrdinal && (!sameIdentity(appTarget, acceptedTarget) || !sameIdentity(channelRole, acceptedChannelRole)) {
			return invalid("inconsistent_relationship", "equal ordinal must preserve target and channel role")
		}
		if channelRole["version"].(int64) > acceptedChannelRole["version"].(int64) {
			return invalid("inconsistent_relationship", "applicability channel role is ahead")
		}
		if channelRole["version"].(int64) == acceptedChannelRole["version"].(int64) && !sameIdentity(channelRole, acceptedChannelRole) {
			return invalid("inconsistent_relationship", "equal channel role version identity differs")
		}
		exp, err := stringValue(a["applicabilityExpiresAt"], "applicabilityExpiresAt", 20)
		if err != nil {
			return err
		}
		const expiryLayout = "2006-01-02T15:04:05Z"
		if !regexp.MustCompile(`^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$`).MatchString(exp) {
			return invalid("invalid_value", "invalid UTC expiry form")
		}
		parsedExpiry, err := time.Parse(expiryLayout, exp)
		if err != nil || parsedExpiry.Year() < 1 || parsedExpiry.UTC().Format(expiryLayout) != exp {
			return invalid("invalid_value", "invalid UTC expiry date")
		}
	}
	return nil
}

func object(v any, where string, keys ...string) (map[string]any, error) {
	m, ok := v.(map[string]any)
	if !ok {
		return nil, strictjson.Fail("wrong_type", "%s is not an object", where)
	}
	if len(keys) == 1 && keys[0] == "" {
		for k := range m {
			if !oneOf(k, "stable", "beta", "dev") {
				return nil, invalid("invalid_value", "unknown channel")
			}
		}
		return m, nil
	}
	return strictjson.Object(v, where, keys)
}

func metadata(v any, where string, max int64) (map[string]any, error) {
	m, err := object(v, where, "length", "sha256", "version")
	if err != nil {
		return nil, err
	}
	if _, err = integer(m["version"], where+".version", 1, 1<<53-1); err != nil {
		return nil, err
	}
	if _, err = integer(m["length"], where+".length", 1, max); err != nil {
		return nil, err
	}
	d, err := stringValue(m["sha256"], where+".sha256", 64)
	if err != nil {
		return nil, err
	}
	if !digestRE.MatchString(d) {
		return nil, invalid("invalid_value", "%s digest", where)
	}
	m["version"], _ = integer(m["version"], "version", 1, 1<<53-1)
	m["length"], _ = integer(m["length"], "length", 1, max)
	return m, nil
}

func target(v any) (map[string]any, error) {
	m, err := object(v, "target", "length", "name", "sha256")
	if err != nil {
		return nil, err
	}
	name, err := stringValue(m["name"], "target.name", 165)
	if err != nil {
		return nil, err
	}
	d, err := stringValue(m["sha256"], "target.sha256", 64)
	if err != nil {
		return nil, err
	}
	n, err := integer(m["length"], "target.length", 1, 128*1024*1024)
	if err != nil {
		return nil, err
	}
	suffix := strings.TrimPrefix(name, d+".")
	if !digestRE.MatchString(d) || !strings.HasPrefix(name, d+".") || !regexp.MustCompile(`^[a-z0-9][a-z0-9.-]{0,95}$`).MatchString(suffix) || strings.HasSuffix(suffix, ".") {
		return nil, invalid("invalid_value", "target identity")
	}
	m["length"] = n
	return m, nil
}

func assignmentIdentity(v any) (map[string]any, error) {
	m, err := object(v, "assignmentTarget", "length", "name", "sha256")
	if err != nil {
		return nil, err
	}
	name, err := stringValue(m["name"], "assignmentTarget.name", 256)
	if err != nil {
		return nil, err
	}
	d, err := stringValue(m["sha256"], "assignmentTarget.sha256", 64)
	if err != nil {
		return nil, err
	}
	n, err := integer(m["length"], "assignmentTarget.length", 1, 8192)
	if err != nil {
		return nil, err
	}
	if !digestRE.MatchString(d) || !strings.HasSuffix(name, ".assignment.json") {
		return nil, invalid("invalid_value", "assignment identity")
	}
	m["length"] = n
	return m, nil
}

func integer(v any, where string, lo, hi int64) (int64, error) {
	if i, ok := v.(int64); ok {
		if i < lo || i > hi {
			return 0, invalid("invalid_value", "%s out of range", where)
		}
		return i, nil
	}
	n, ok := v.(json.Number)
	if !ok {
		return 0, strictjson.Fail("wrong_type", "%s is not an integer", where)
	}
	i, err := n.Int64()
	if err != nil || i < lo || i > hi {
		return 0, invalid("invalid_value", "%s out of range", where)
	}
	return i, nil
}

func stringValue(v any, where string, max int) (string, error) {
	s, ok := v.(string)
	if !ok {
		return "", strictjson.Fail("wrong_type", "%s is not a string", where)
	}
	if len(s) > max {
		return "", invalid("invalid_value", "%s is too long", where)
	}
	return s, nil
}

func identityNotAhead(top, role map[string]any) bool {
	return top["version"].(int64) > role["version"].(int64) || sameIdentity(top, role)
}

func sameIdentity(a, b map[string]any) bool {
	return a["version"] == b["version"] && a["sha256"] == b["sha256"] && a["length"] == b["length"] && a["name"] == b["name"]
}

func oneOf(s string, values ...string) bool {
	for _, v := range values {
		if s == v {
			return true
		}
	}
	return false
}
func invalid(rule, format string, args ...any) error { return strictjson.Fail(rule, format, args...) }

func canonicalJSON(v any) ([]byte, error) {
	var b bytes.Buffer
	if err := writeCanonical(&b, v); err != nil {
		return nil, err
	}
	return b.Bytes(), nil
}

func writeCanonical(b *bytes.Buffer, v any) error {
	switch x := v.(type) {
	case map[string]any:
		keys := make([]string, 0, len(x))
		for k := range x {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		b.WriteByte('{')
		for i, k := range keys {
			if i > 0 {
				b.WriteByte(',')
			}
			key, _ := json.Marshal(k)
			b.Write(key)
			b.WriteByte(':')
			if err := writeCanonical(b, x[k]); err != nil {
				return err
			}
		}
		b.WriteByte('}')
	case []any:
		b.WriteByte('[')
		for i, v := range x {
			if i > 0 {
				b.WriteByte(',')
			}
			if err := writeCanonical(b, v); err != nil {
				return err
			}
		}
		b.WriteByte(']')
	case json.Number:
		if strings.ContainsAny(string(x), ".eE+") || (len(x) > 1 && strings.HasPrefix(string(x), "0")) || strings.HasPrefix(string(x), "-0") {
			return fmt.Errorf("noncanonical integer")
		}
		b.WriteString(string(x))
	case string:
		raw, _ := json.Marshal(x)
		b.Write(raw)
	case bool:
		if x {
			b.WriteString("true")
		} else {
			b.WriteString("false")
		}
	case nil:
		b.WriteString("null")
	default:
		return fmt.Errorf("unsupported JSON value %T", v)
	}
	return nil
}

func TestStateV1Corpus(t *testing.T) {
	fixtures := filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1")
	for _, side := range []string{"valid", "invalid"} {
		files, err := filepath.Glob(filepath.Join(fixtures, side, "*.json"))
		if err != nil {
			t.Fatal(err)
		}
		if len(files) == 0 {
			t.Fatalf("no %s fixtures", side)
		}
		for _, name := range files {
			raw, err := os.ReadFile(name)
			if err != nil {
				t.Fatal(err)
			}
			want := strings.SplitN(filepath.Base(name), "--", 2)[0]
			if side == "invalid" && want == "wrong_root" {
				if err := validate(raw, testClockBounds()); err != nil {
					t.Errorf("%s: state shape should load before caller binding: %v", name, err)
					continue
				}
				var state transitionState
				if err := json.Unmarshal(raw, &state); err != nil {
					t.Fatal(err)
				}
				initial := transitionIdentity{Version: 1, SHA256: strings.Repeat("a", 64), Length: 2829}
				got := checkEnrollmentBinding(
					enrollmentMarker{Present: true, Environment: "test", InitialRoot: initial}, &state,
					enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
						InitialRoot: initial, CurrentRoot: initial, Kind: "approved-disposable-anchor", ChainValid: true, InputPresent: true,
					}},
				)
				if got != enrollmentBindingError {
					t.Errorf("%s: binding result = %s, want %s", name, got, enrollmentBindingError)
				}
				continue
			}
			if err := validate(raw, testClockBounds()); side == "valid" && err != nil {
				t.Errorf("%s: %v", name, err)
			} else if side == "invalid" {
				if err == nil || strictjson.Rule(err) != want {
					t.Errorf("%s: got %v, want %s", name, err, want)
				}
			}
		}
	}
}

func TestStateV1GeneratedOversize(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "valid", "minimal.json"))
	if err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		size int
		rule string
	}{{65536, "noncanonical"}, {65537, "too_large"}} {
		padded := append(append([]byte(nil), raw[:len(raw)-1]...), bytes.Repeat([]byte(" "), tc.size-len(raw))...)
		padded = append(padded, '}')
		if len(padded) != tc.size {
			t.Fatalf("generated size %d, want %d", len(padded), tc.size)
		}
		if err := validate(padded, testClockBounds()); err == nil || strictjson.Rule(err) != tc.rule {
			t.Errorf("%d-byte record error = %v, want %s", tc.size, err, tc.rule)
		}
	}
}

func TestStateV1ReleasePolicyParityRegressionCases(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures", "standalone-qa-state-v1", "valid", "populated.json"))
	if err != nil {
		t.Fatal(err)
	}
	var state map[string]any
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.UseNumber()
	if err := decoder.Decode(&state); err != nil {
		t.Fatal(err)
	}
	accepted := state["accepted"].(map[string]any)["dev"].(map[string]any)
	target := accepted["target"].(map[string]any)
	base := int64(1795953600000000000)

	makeRecord := func(last, acceptedAt int64, targetName, expiry string) []byte {
		clone, err := strictjson.Parse(raw, maxRecord, 8)
		if err != nil {
			t.Fatal(err)
		}
		record := clone.(map[string]any)
		record["lastTrustedUnixNano"] = json.Number(fmt.Sprint(last))
		acceptedRecord := record["accepted"].(map[string]any)["dev"].(map[string]any)
		acceptedRecord["acceptedAtUnixNano"] = json.Number(fmt.Sprint(acceptedAt))
		acceptedRecord["target"].(map[string]any)["name"] = targetName
		appRecord := record["applicability"].(map[string]any)["dev"].(map[string]any)
		appRecord["applicabilityExpiresAt"] = expiry
		appRecord["target"].(map[string]any)["name"] = targetName
		assignment := appRecord["assignmentTarget"].(map[string]any)
		assignment["name"] = "dev/" + targetName + ".assignment.json"
		out, err := canonicalJSON(record)
		if err != nil {
			t.Fatal(err)
		}
		return out
	}
	targetName := target["name"].(string)
	tests := []struct {
		name       string
		raw        []byte
		wantReject bool
	}{
		{"target suffix ending in dot", makeRecord(base, base, strings.TrimSuffix(targetName, ".exe")+".exe.", "2026-12-29T12:30:00Z"), true},
		{"year zero expiry", makeRecord(base, base, targetName, "0000-01-01T00:00:00Z"), true},
		{"accepted timestamp below clock window", makeRecord(base, 1, targetName, "2026-12-29T12:30:00Z"), true},
	}
	for _, value := range []int64{base - 1, base, base + 1, base + 1, base + 2, base + 3} {
		bounds := clockBounds{earliest: base, latest: base + 2}
		wantReject := value < bounds.earliest || value > bounds.latest
		tests = append(tests, struct {
			name       string
			raw        []byte
			wantReject bool
		}{fmt.Sprintf("lastTrustedUnixNano boundary %d", value), makeRecord(value, value, targetName, "2026-12-29T12:30:00Z"), wantReject})
		tests = append(tests, struct {
			name       string
			raw        []byte
			wantReject bool
		}{fmt.Sprintf("acceptedAtUnixNano boundary %d", value), makeRecord(base+2, value, targetName, "2026-12-29T12:30:00Z"), wantReject})
	}
	for _, value := range []string{"9223372036854775807", "9223372036854775808"} {
		raw := makeRecord(9223372036854775807, 9223372036854775807, targetName, "2026-12-29T12:30:00Z")
		if value == "9223372036854775808" {
			raw = bytes.ReplaceAll(raw, []byte("9223372036854775807"), []byte(value))
		}
		tests = append(tests, struct {
			name       string
			raw        []byte
			wantReject bool
		}{"lastTrustedUnixNano " + value, raw, true})
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			bounds := testClockBounds()
			if strings.Contains(tc.name, "boundary") {
				bounds = clockBounds{earliest: base, latest: base + 2}
			}
			err := validate(tc.raw, bounds)
			if tc.wantReject && err == nil {
				t.Fatal("accepted, want rejection")
			}
			if !tc.wantReject && err != nil {
				t.Fatalf("rejected: %v", err)
			}
		})
	}
}
