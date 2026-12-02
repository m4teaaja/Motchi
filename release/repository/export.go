package repository

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

const indexName = "inventory-v1.json"

func (e *Export) Validate() error {
	if e == nil || e.Index.Schema != 1 || e.Index.Kind != "motchi-qa-release-inventory" ||
		(e.Index.Environment != policy.Local && e.Index.Environment != policy.Test) ||
		e.Index.AuthoredAt.IsZero() || e.Index.AuthoredAt.Nanosecond() != 0 || !e.Index.AuthoredAt.Equal(e.Index.AuthoredAt.UTC()) ||
		e.Index.Profile != "standalone-dev-windows-x64" || e.Index.OSBuild < 22000 || e.Index.OSBuild > 99999 ||
		e.Index.ABIMajor != 1 || e.Index.ABIMinor < 0 || e.Index.ABIMinor > 65535 ||
		len(e.Index.Channels) == 0 || len(e.Index.Channels) > 3 || len(e.Files) == 0 {
		return ErrRepository
	}
	if e.Index.Versions.Timestamp < 1 || e.Index.Versions.Snapshot < 1 || e.Index.Versions.Targets < 1 ||
		!recordMatches(e.Files, e.Index.Root, "root.json") || !recordMatches(e.Files, e.Index.Timestamp, "metadata/timestamp.json") ||
		!recordMatches(e.Files, e.Index.Snapshot, fmt.Sprintf("metadata/%d.snapshot.json", e.Index.Versions.Snapshot)) ||
		!recordMatches(e.Files, e.Index.Targets, fmt.Sprintf("metadata/%d.targets.json", e.Index.Versions.Targets)) {
		return ErrRepository
	}
	expected := map[string]bool{e.Index.Root.Path: true, e.Index.Timestamp.Path: true, e.Index.Snapshot.Path: true, e.Index.Targets.Path: true}
	previousChannel := ""
	var targetIdentity string
	for _, row := range e.Index.Channels {
		channel := string(row.Channel)
		if channel != "stable" && channel != "beta" && channel != "dev" ||
			previousChannel != "" && channel <= previousChannel || row.RoleVersion < 1 ||
			row.PromotionOrdinal < 1 || row.PromotionOrdinal > policy.MaxOrdinal ||
			!safeRelativePath(row.Metadata.Root) || row.Metadata.Root != "root.json" ||
			row.Metadata.Timestamp != e.Index.Timestamp.Path || row.Metadata.Snapshot != e.Index.Snapshot.Path ||
			row.Metadata.Targets != e.Index.Targets.Path ||
			row.Metadata.Channel != fmt.Sprintf("metadata/%d.%s.json", row.RoleVersion, channel) {
			return ErrRepository
		}
		previousChannel = channel
		if !recordMatches(e.Files, row.ChannelMetadata, row.Metadata.Channel) ||
			!recordMatches(e.Files, row.Target, row.Target.Path) || !recordMatches(e.Files, row.Assignment, row.Assignment.Path) ||
			!recordMatches(e.Files, row.Evidence, row.Evidence.Path) ||
			row.Target.Path != "targets/"+targetName(row.Target.Path) ||
			row.Assignment.Path != "assignments/"+channel+"/"+targetName(row.Target.Path)+".assignment.json" ||
			row.Evidence.Path != "evidence/"+row.Evidence.SHA256+".json" ||
			row.Target.SHA256 != strings.SplitN(targetName(row.Target.Path), ".", 2)[0] {
			return ErrRepository
		}
		if targetIdentity == "" {
			targetIdentity = row.Target.SHA256 + ":" + fmt.Sprint(row.Target.Length) + ":" + row.Target.Path
		} else if targetIdentity != row.Target.SHA256+":"+fmt.Sprint(row.Target.Length)+":"+row.Target.Path {
			return ErrRepository
		}
		for _, path := range []string{row.ChannelMetadata.Path, row.Target.Path, row.Assignment.Path, row.Evidence.Path} {
			if !safeRelativePath(path) {
				return ErrRepository
			}
			expected[path] = true
		}
	}
	if len(expected) != len(e.Files) {
		return ErrRepository
	}
	for path := range e.Files {
		if !expected[path] || !safeRelativePath(path) {
			return ErrRepository
		}
	}
	return nil
}

func (e *Export) Package(channel policy.Channel) (Package, error) {
	if err := e.Validate(); err != nil {
		return Package{}, err
	}
	var row *ChannelRecord
	for i := range e.Index.Channels {
		if e.Index.Channels[i].Channel == channel {
			row = &e.Index.Channels[i]
			break
		}
	}
	if row == nil {
		return Package{}, ErrRepository
	}
	get := func(record FileRecord) ([]byte, error) {
		data, ok := e.Files[record.Path]
		if !ok || !recordMatches(e.Files, record, record.Path) {
			return nil, ErrRepository
		}
		return bytes.Clone(data), nil
	}
	root, err := get(e.Index.Root)
	if err != nil {
		return Package{}, err
	}
	timestamp, err := get(e.Index.Timestamp)
	if err != nil {
		return Package{}, err
	}
	snapshot, err := get(e.Index.Snapshot)
	if err != nil {
		return Package{}, err
	}
	targets, err := get(e.Index.Targets)
	if err != nil {
		return Package{}, err
	}
	channelMeta, err := get(row.ChannelMetadata)
	if err != nil {
		return Package{}, err
	}
	assignment, err := get(row.Assignment)
	if err != nil {
		return Package{}, err
	}
	evidence, err := get(row.Evidence)
	if err != nil {
		return Package{}, err
	}
	target, err := get(row.Target)
	if err != nil {
		return Package{}, err
	}
	name := targetName(row.Target.Path)
	return Package{Channel: channel, Name: name, Bundle: tuf.Bundle{Root: root, Timestamp: timestamp, Snapshot: snapshot, Targets: targets, Channel: channelMeta},
		Assignment: assignment, Evidence: evidence, Target: target}, nil
}

func (e *Export) Write(destination string) error {
	if err := e.Validate(); err != nil {
		return err
	}
	if destination == "" {
		return ErrInvalid
	}
	absolute, err := filepath.Abs(destination)
	if err != nil {
		return err
	}
	if _, err = os.Lstat(absolute); err == nil {
		return ErrImmutable
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	parent := filepath.Dir(absolute)
	if err = os.MkdirAll(parent, 0700); err != nil {
		return err
	}
	tmp, err := os.MkdirTemp(parent, ".motchi-qa-repo-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	index, err := json.MarshalIndent(e.Index, "", "  ")
	if err != nil {
		return ErrRepository
	}
	for path, data := range e.Files {
		if !safeRelativePath(path) {
			return ErrRepository
		}
		file := filepath.Join(tmp, filepath.FromSlash(path))
		if err = os.MkdirAll(filepath.Dir(file), 0700); err != nil {
			return err
		}
		if err = os.WriteFile(file, data, 0600); err != nil {
			return err
		}
	}
	if err = os.WriteFile(filepath.Join(tmp, indexName), append(index, '\n'), 0600); err != nil {
		return err
	}
	if err = os.Rename(tmp, absolute); err != nil {
		return err
	}
	return nil
}

func Load(directory string) (*Export, error) {
	base, err := filepath.Abs(directory)
	if err != nil {
		return nil, err
	}
	baseInfo, err := os.Lstat(base)
	if err != nil || !baseInfo.IsDir() || baseInfo.Mode()&os.ModeSymlink != 0 {
		return nil, ErrRepository
	}
	indexPath := filepath.Join(base, indexName)
	info, err := os.Lstat(indexPath)
	if err != nil || !info.Mode().IsRegular() || info.Size() > 1<<20 {
		return nil, ErrRepository
	}
	raw, err := os.ReadFile(indexPath)
	if err != nil || !uniqueJSON(raw) {
		return nil, ErrRepository
	}
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	var index Index
	if err = decoder.Decode(&index); err != nil {
		return nil, ErrRepository
	}
	if err = decoder.Decode(new(any)); err != io.EOF {
		return nil, ErrRepository
	}
	export := &Export{Index: index, Files: make(map[string][]byte)}
	paths := []FileRecord{index.Root, index.Timestamp, index.Snapshot, index.Targets}
	for _, row := range index.Channels {
		paths = append(paths, row.ChannelMetadata, row.Target, row.Assignment, row.Evidence)
	}
	for _, record := range paths {
		if !safeRelativePath(record.Path) {
			return nil, ErrRepository
		}
		limit := maxFileLength(record.Path)
		if record.Length < 1 || limit == 0 || record.Length > limit || !sourceDigestPattern.MatchString(record.SHA256) {
			return nil, ErrRepository
		}
		data, readErr := readNoFollow(base, record.Path, record.Length)
		if readErr != nil {
			return nil, ErrRepository
		}
		if old, ok := export.Files[record.Path]; ok && !bytes.Equal(old, data) {
			return nil, ErrRepository
		}
		export.Files[record.Path] = data
	}
	if err := export.Validate(); err != nil {
		return nil, err
	}
	return export, nil
}

func recordMatches(files map[string][]byte, record FileRecord, path string) bool {
	limit := maxFileLength(path)
	if record.Path != path || !safeRelativePath(path) || record.Length < 1 || limit == 0 || record.Length > limit ||
		!sourceDigestPattern.MatchString(record.SHA256) {
		return false
	}
	data, ok := files[path]
	return ok && int64(len(data)) == record.Length && policy.Digest(data) == record.SHA256
}

func safeRelativePath(path string) bool {
	if path == "" || strings.ContainsAny(path, "\\:\x00") || strings.HasPrefix(path, "/") || filepath.IsAbs(path) {
		return false
	}
	if path != "root.json" && !strings.HasPrefix(path, "metadata/") && !strings.HasPrefix(path, "targets/") &&
		!strings.HasPrefix(path, "assignments/") && !strings.HasPrefix(path, "evidence/") {
		return false
	}
	for _, part := range strings.Split(path, "/") {
		if part == "" || part == "." || part == ".." {
			return false
		}
	}
	return filepath.ToSlash(filepath.Clean(filepath.FromSlash(path))) == path
}

func maxFileLength(path string) int64 {
	switch {
	case path == "root.json", strings.HasPrefix(path, "metadata/"):
		return 1 << 20
	case strings.HasPrefix(path, "targets/"):
		return policy.MaxArtifactBytes
	case strings.HasPrefix(path, "assignments/"):
		return maxAssignmentBytes
	case strings.HasPrefix(path, "evidence/"):
		return maxEvidenceBytes
	default:
		return 0
	}
}

func readNoFollow(base, relative string, expected int64) ([]byte, error) {
	if !safeRelativePath(relative) {
		return nil, ErrRepository
	}
	current := base
	parts := strings.Split(relative, "/")
	var finalInfo os.FileInfo
	for i, part := range parts {
		current = filepath.Join(current, part)
		info, err := os.Lstat(current)
		if err != nil || info.Mode()&os.ModeSymlink != 0 {
			return nil, ErrRepository
		}
		if i < len(parts)-1 && !info.IsDir() {
			return nil, ErrRepository
		}
		if i == len(parts)-1 {
			if !info.Mode().IsRegular() || info.Size() != expected {
				return nil, ErrRepository
			}
			finalInfo = info
		}
	}
	file, err := os.Open(current)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	openedInfo, err := file.Stat()
	if err != nil || !openedInfo.Mode().IsRegular() || openedInfo.Size() != expected || !os.SameFile(finalInfo, openedInfo) {
		return nil, ErrRepository
	}
	data, err := io.ReadAll(io.LimitReader(file, expected+1))
	if err != nil || int64(len(data)) != expected {
		return nil, ErrRepository
	}
	return data, nil
}

func targetName(path string) string { return strings.TrimPrefix(path, "targets/") }

var _ = tuf.Bundle{}
