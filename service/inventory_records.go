package service

import (
	"bytes"
	"encoding/json"
	"encoding/json/jsontext"
	"regexp"
	"slices"
	"strings"
	"unicode/utf8"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

const maxEvidence = 65536
const maxAssignment = 8192

var (
	releaseSHA        = regexp.MustCompile("^[0-9a-f]{64}$")
	releaseCommit     = regexp.MustCompile("^[0-9a-f]{40}$")
	releaseTag        = regexp.MustCompile("^v(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\\.[0-9A-Za-z-]+)*)?$")
	releaseRef        = regexp.MustCompile("^refs/(heads|pull|tags)/[A-Za-z0-9._/-]{1,180}$")
	evidenceName      = regexp.MustCompile("^[A-Za-z0-9._-]{1,128}$")
	checkName         = regexp.MustCompile("^[a-z0-9][a-z0-9-]{0,62}$")
	gateID            = regexp.MustCompile("^Q(0[1-9]|1[0-6])$")
	approvalReference = regexp.MustCompile("^[A-Za-z0-9._:/#-]{1,128}$")
)

type releaseObject map[string]json.RawMessage

// These helpers apply the frozen case-sensitive, required-field record shapes.
// Nullable fields are checked explicitly at the use site.
func releaseFields(raw []byte, fields string) releaseObject {
	var object releaseObject
	if json.Unmarshal(raw, &object) != nil {
		return nil
	}
	keys := strings.Fields(fields)
	if len(object) != len(keys) {
		return nil
	}
	for _, key := range keys {
		if object[key] == nil {
			return nil
		}
	}
	return object
}

func releaseValue[T any](raw json.RawMessage) (value T) {
	_ = json.Unmarshal(raw, &value)
	return
}

func releaseArray(raw json.RawMessage, minCount, maxCount int) ([]json.RawMessage, bool) {
	var rows []json.RawMessage
	if json.Unmarshal(raw, &rows) != nil || rows == nil || len(rows) < minCount || len(rows) > maxCount {
		return nil, false
	}
	return rows, true
}

func recordText(s string, limit int) bool {
	return len(s) > 0 && utf8.RuneCountInString(s) <= limit && strings.IndexFunc(s, func(r rune) bool { return r < 32 }) < 0
}

func rawRecord(raw []byte, limit int) bool {
	return len(raw) > 0 && len(raw) <= limit && jsontext.Value(raw).IsValid() && uniqueJSON(raw)
}

func verifyAssignment(raw []byte, v verifiedRelease) (tag, evidence string, ok bool) {
	if !rawRecord(raw, maxAssignment) {
		return "", "", false
	}
	m := releaseFields(raw, "schema kind environment channel target promotionOrdinal sourceCommit tag evidenceSha256 approvals signedRole")
	t := releaseFields(m["target"], "name sha256 length")
	r := releaseFields(m["signedRole"], "role version")
	a := v.custom
	c := string(a.Channel)
	if releaseValue[int](m["schema"]) != 1 || releaseValue[string](m["kind"]) != "channel-assignment" ||
		releaseValue[string](m["environment"]) != string(a.Environment) || releaseValue[string](m["channel"]) != c ||
		releaseValue[int64](m["promotionOrdinal"]) != a.Promotion || releaseValue[string](m["sourceCommit"]) != a.SourceCommit ||
		releaseValue[string](t["name"]) != v.identity.Name || releaseValue[string](t["sha256"]) != v.identity.SHA256 ||
		releaseValue[int64](t["length"]) != v.identity.Length || releaseValue[string](r["role"]) != c ||
		releaseValue[int64](r["version"]) != v.roles.Channel.Version {
		return "", "", false
	}
	if !bytes.Equal(m["tag"], []byte("null")) {
		tag = releaseValue[string](m["tag"])
		if len(tag) > 65 || !releaseTag.MatchString(tag) {
			return "", "", false
		}
	}
	evidence = releaseValue[string](m["evidenceSha256"])
	rows, ok := releaseArray(m["approvals"], 1, 8)
	if !ok || !releaseSHA.MatchString(evidence) {
		return "", "", false
	}
	owner, automation := false, false
	for _, row := range rows {
		approval := releaseFields(row, "role reference")
		if !approvalReference.MatchString(releaseValue[string](approval["reference"])) {
			return "", "", false
		}
		switch releaseValue[string](approval["role"]) {
		case "owner":
			owner = true
		case "automation-dev":
			automation = true
		case "release-operator":
		default:
			return "", "", false
		}
	}
	return tag, evidence, c == "dev" || owner && !automation
}

func verifyEvidence(raw []byte, v verifiedRelease, tag, digest string) bool {
	if !rawRecord(raw, maxEvidence) || policy.Digest(raw) != digest {
		return false
	}
	m := releaseFields(raw, "schema kind source build artifacts ci tests channelAssignment")
	src := releaseFields(m["source"], "repository commit ref tag")
	build := releaseFields(m["build"], "toolchainLockSha256 matchesLock invocations")
	if releaseValue[int](m["schema"]) != 1 || releaseValue[string](m["kind"]) != "ci-evidence" ||
		!bytes.Equal(m["channelAssignment"], []byte("null")) ||
		releaseValue[string](src["repository"]) != "m4teaaja/Motchi" ||
		releaseValue[string](src["commit"]) != v.custom.SourceCommit ||
		!releaseRef.MatchString(releaseValue[string](src["ref"])) ||
		!releaseSHA.MatchString(releaseValue[string](build["toolchainLockSha256"])) ||
		!bytes.Equal(build["matchesLock"], []byte("true")) {
		return false
	}
	if tag == "" {
		if !bytes.Equal(src["tag"], []byte("null")) {
			return false
		}
	} else {
		evidenceTag := releaseFields(src["tag"], "name object")
		if releaseValue[string](evidenceTag["name"]) != tag || !releaseCommit.MatchString(releaseValue[string](evidenceTag["object"])) {
			return false
		}
	}
	invocations, ok := releaseArray(build["invocations"], 1, 16)
	if !ok {
		return false
	}
	for _, invocation := range invocations {
		if !recordText(releaseValue[string](invocation), 256) {
			return false
		}
	}
	digests, ok := releaseArtifacts(m["artifacts"], v)
	return ok && releaseChecks(m["ci"]) && releaseResults(m["tests"], v.identity.SHA256, v.custom.Profiles[0], digests)
}

func releaseArtifacts(raw []byte, v verifiedRelease) (map[string]bool, bool) {
	rows, ok := releaseArray(raw, 1, 64)
	if !ok {
		return nil, false
	}
	digests := make(map[string]bool, len(rows))
	matches := 0
	_, logicalName, _ := strings.Cut(v.identity.Name, ".")
	for _, row := range rows {
		m := releaseFields(row, "name kind platform sha256 length")
		name, sha := releaseValue[string](m["name"]), releaseValue[string](m["sha256"])
		kind, platform := releaseValue[string](m["kind"]), releaseValue[string](m["platform"])
		length := int64(-1)
		if json.Unmarshal(m["length"], &length) != nil || length < 0 || length > policy.MaxOrdinal ||
			!evidenceName.MatchString(name) || !releaseSHA.MatchString(sha) ||
			!slices.Contains([]string{"standalone-runtime-exe", "test-report", "toolchain-identity"}, kind) ||
			!slices.Contains([]string{"windows-x64", "linux-x64", "any"}, platform) {
			return nil, false
		}
		if name == logicalName {
			if sha != v.identity.SHA256 || length != v.identity.Length || kind != v.custom.ArtifactKind || platform != v.custom.Platform {
				return nil, false
			}
			matches++
		}
		digests[sha] = true
	}
	return digests, matches == 1
}

func releaseChecks(raw []byte) bool {
	m := releaseFields(raw, "provider workflow runId runAttempt event checks gate")
	g := releaseFields(m["gate"], "name conclusion")
	run, attempt := releaseValue[int64](m["runId"]), releaseValue[int64](m["runAttempt"])
	if releaseValue[string](m["provider"]) != "github-actions" || releaseValue[string](m["workflow"]) != ".github/workflows/ci.yml" ||
		run < 1 || run > policy.MaxOrdinal || attempt < 1 || attempt > 1000 ||
		!slices.Contains([]string{"push", "workflow_dispatch"}, releaseValue[string](m["event"])) ||
		releaseValue[string](g["name"]) != "ci-gate" || releaseValue[string](g["conclusion"]) != "success" {
		return false
	}
	rows, ok := releaseArray(m["checks"], 1, 32)
	if !ok {
		return false
	}
	seen := make(map[string]bool, len(rows))
	for _, row := range rows {
		c := releaseFields(row, "name conclusion")
		name := releaseValue[string](c["name"])
		if !checkName.MatchString(name) || seen[name] || releaseValue[string](c["conclusion"]) != "success" {
			return false
		}
		seen[name] = true
	}
	for _, name := range []string{"windows-native", "go-test", "c-header-linux", "dependency-graph", "forbidden-paths", "secret-scan"} {
		if !seen[name] {
			return false
		}
	}
	return true
}

func releaseResults(raw []byte, target, profile string, digests map[string]bool) bool {
	rows, ok := releaseArray(raw, 1, 64)
	if !ok {
		return false
	}
	passed := make(map[string]bool, 2)
	for _, row := range rows {
		m := releaseFields(row, "id scope result artifactSha256 evidence")
		result := releaseValue[string](m["result"])
		id, scope := releaseValue[string](m["id"]), releaseValue[string](m["scope"])
		if !gateID.MatchString(id) || !recordText(scope, 200) ||
			!recordText(releaseValue[string](m["evidence"]), 200) ||
			!slices.Contains([]string{"PASS", "FAIL", "BLOCKED", "NOT_RUN"}, result) {
			return false
		}
		if !bytes.Equal(m["artifactSha256"], []byte("null")) {
			sha := releaseValue[string](m["artifactSha256"])
			if !digests[sha] || sha == target && result != "PASS" {
				return false
			}
			if sha == target && scope == profile {
				passed[id] = true
			}
		}
	}
	return passed["Q01"] && passed["Q12"]
}
