package service

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

const maxInventoryIndex = 1 << 20

type releaseFileRecord struct {
	Path   string `json:"path"`
	SHA256 string `json:"sha256"`
	Length int64  `json:"length"`
}

type releaseInventory struct {
	Schema      int    `json:"schema"`
	Kind        string `json:"kind"`
	Environment string `json:"environment"`
	AuthoredAt  string `json:"authoredAt"`
	Profile     string `json:"profile"`
	OSBuild     int    `json:"osBuild"`
	ABIMajor    int    `json:"abiMajor"`
	ABIMinor    int    `json:"abiMinor"`
	Versions    struct {
		Timestamp int64 `json:"timestamp"`
		Snapshot  int64 `json:"snapshot"`
		Targets   int64 `json:"targets"`
	} `json:"versions"`
	Root      releaseFileRecord `json:"root"`
	Timestamp releaseFileRecord `json:"timestamp"`
	Snapshot  releaseFileRecord `json:"snapshot"`
	Targets   releaseFileRecord `json:"targets"`
	Channels  []struct {
		Channel          string            `json:"channel"`
		RoleVersion      int64             `json:"roleVersion"`
		PromotionOrdinal int64             `json:"promotionOrdinal"`
		ChannelMetadata  releaseFileRecord `json:"channelMetadata"`
		Target           releaseFileRecord `json:"target"`
		Assignment       releaseFileRecord `json:"assignment"`
		Evidence         releaseFileRecord `json:"evidence"`
		Metadata         struct {
			Root      string `json:"root"`
			Timestamp string `json:"timestamp"`
			Snapshot  string `json:"snapshot"`
			Targets   string `json:"targets"`
			Channel   string `json:"channel"`
		} `json:"metadata"`
	} `json:"channels"`
}

// LoadPinnedReleaseInventory consumes the frozen inventory-v1 export contract.
// The deployment pin is independent of the export directory, so restart cannot
// silently choose another validly signed but older export.
func LoadPinnedReleaseInventory(dir, pinnedSHA256, serviceEnvironment string) ([]ReleaseInput, policy.Host, policy.MetadataIdentity, error) {
	if len(pinnedSHA256) != 64 || !lowerHex(pinnedSHA256) || validateExternalDirectory(dir, false) != nil {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrInvalid
	}
	indexPath := filepath.Join(dir, "inventory-v1.json")
	indexBytes, err := readInventoryPath(dir, indexPath, maxInventoryIndex)
	if err != nil || HashReleaseIndex(indexBytes) != pinnedSHA256 || !uniqueJSON(indexBytes) {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	var inventory releaseInventory
	decoder := json.NewDecoder(bytes.NewReader(indexBytes))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&inventory); err != nil {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	if err := decoder.Decode(new(any)); err != io.EOF || !validInventoryShape(indexBytes, inventory, serviceEnvironment) {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	files := map[string]releaseFileRecord{}
	add := func(record releaseFileRecord, maxBytes int64) error {
		if !validFileRecord(record, maxBytes) {
			return ErrUnavailable
		}
		if prior, ok := files[record.Path]; ok && prior != record {
			return ErrUnavailable
		}
		files[record.Path] = record
		return nil
	}
	if add(inventory.Root, policy.MaxRootBytes) != nil || add(inventory.Timestamp, policy.MaxTimestampBytes) != nil ||
		add(inventory.Snapshot, policy.MaxSnapshotBytes) != nil || add(inventory.Targets, policy.MaxTargetsBytes) != nil {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	for _, channel := range inventory.Channels {
		if add(channel.ChannelMetadata, policy.MaxTargetsBytes) != nil || add(channel.Target, maxTarget) != nil ||
			add(channel.Assignment, maxAssignment) != nil || add(channel.Evidence, maxEvidence) != nil {
			return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
		}
	}
	if err := inventoryPaths(dir, files); err != nil {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	loaded := make(map[string][]byte, len(files))
	for path, record := range files {
		data, err := readInventoryPath(dir, filepath.Join(dir, filepath.FromSlash(path)), record.Length)
		if err != nil || int64(len(data)) != record.Length || policy.Digest(data) != record.SHA256 {
			return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
		}
		loaded[path] = data
	}
	rootVersion, err := tufMetadataVersion(loaded[inventory.Root.Path])
	if err != nil || rootVersion < 1 {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	root := policy.MetadataIdentity{Version: rootVersion, SHA256: inventory.Root.SHA256, Length: inventory.Root.Length}
	if !root.Valid(policy.MaxRootBytes) {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	if version, err := tufMetadataVersion(loaded[inventory.Timestamp.Path]); err != nil || version != inventory.Versions.Timestamp {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	if version, err := tufMetadataVersion(loaded[inventory.Snapshot.Path]); err != nil || version != inventory.Versions.Snapshot {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	if version, err := tufMetadataVersion(loaded[inventory.Targets.Path]); err != nil || version != inventory.Versions.Targets {
		return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
	}
	inputs := make([]ReleaseInput, 0, len(inventory.Channels))
	for _, channel := range inventory.Channels {
		if channel.Channel != "dev" {
			return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
		}
		if version, err := tufMetadataVersion(loaded[channel.ChannelMetadata.Path]); err != nil || version != channel.RoleVersion {
			return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
		}
		name := strings.TrimPrefix(channel.Target.Path, "targets/")
		targetBytes := loaded[channel.Target.Path]
		if !targetName.MatchString(name) || channel.Target.SHA256 != strings.SplitN(name, ".", 2)[0] ||
			channel.PromotionOrdinal < 1 || channel.PromotionOrdinal > policy.MaxOrdinal {
			return nil, policy.Host{}, policy.MetadataIdentity{}, ErrUnavailable
		}
		inputs = append(inputs, ReleaseInput{Channel: Dev, Name: name,
			TUF: tuf.Bundle{Root: loaded[inventory.Root.Path], Timestamp: loaded[inventory.Timestamp.Path],
				Snapshot: loaded[inventory.Snapshot.Path], Targets: loaded[inventory.Targets.Path], Channel: loaded[channel.ChannelMetadata.Path]},
			Assignment: loaded[channel.Assignment.Path], Evidence: loaded[channel.Evidence.Path],
			Open: func(ctx context.Context) (io.ReadCloser, error) {
				if ctx.Err() != nil {
					return nil, ErrUnavailable
				}
				return io.NopCloser(bytes.NewReader(bytes.Clone(targetBytes))), nil
			}})
	}
	environment := policy.Environment(inventory.Environment)
	host := policy.Host{Environment: environment, Profile: inventory.Profile, OSBuild: inventory.OSBuild,
		ABIMajor: inventory.ABIMajor, ABIMinor: inventory.ABIMinor}
	return inputs, host, root, nil
}

func validInventoryShape(raw []byte, inv releaseInventory, serviceEnvironment string) bool {
	fields := releaseFields(raw, "schema kind environment authoredAt profile osBuild abiMajor abiMinor versions root timestamp snapshot targets channels")
	versionFields := releaseFields(fields["versions"], "timestamp snapshot targets")
	if inv.Schema != 1 || inv.Kind != "motchi-qa-release-inventory" || inv.Environment != "local" && inv.Environment != "test" ||
		inv.Profile != "standalone-dev-windows-x64" || inv.OSBuild < 22000 || inv.OSBuild > 99999 || inv.ABIMajor != 1 || inv.ABIMinor < 0 || inv.ABIMinor > 65535 ||
		inv.Versions.Timestamp < 1 || inv.Versions.Snapshot < 1 || inv.Versions.Targets < 1 ||
		!((serviceEnvironment == "development" && inv.Environment == "local") || (serviceEnvironment == "test" && inv.Environment == "test")) {
		return false
	}
	if _, err := time.Parse(time.RFC3339, inv.AuthoredAt); err != nil ||
		releaseValue[int64](versionFields["timestamp"]) != inv.Versions.Timestamp ||
		releaseValue[int64](versionFields["snapshot"]) != inv.Versions.Snapshot ||
		releaseValue[int64](versionFields["targets"]) != inv.Versions.Targets {
		return false
	}
	for _, record := range [][]byte{fields["root"], fields["timestamp"], fields["snapshot"], fields["targets"]} {
		if releaseFields(record, "path sha256 length") == nil {
			return false
		}
	}
	if inv.Root.Path != "root.json" || inv.Timestamp.Path != "metadata/timestamp.json" ||
		inv.Snapshot.Path != fmt.Sprintf("metadata/%d.snapshot.json", inv.Versions.Snapshot) ||
		inv.Targets.Path != fmt.Sprintf("metadata/%d.targets.json", inv.Versions.Targets) || len(inv.Channels) < 1 || len(inv.Channels) > 3 {
		return false
	}
	rows, ok := releaseArray(fields["channels"], 1, 3)
	if !ok || len(rows) != len(inv.Channels) {
		return false
	}
	seen := make(map[string]bool, len(rows))
	for i, row := range rows {
		channel := inv.Channels[i]
		object := releaseFields(row, "channel roleVersion promotionOrdinal channelMetadata target assignment evidence metadata")
		metadata := releaseFields(object["metadata"], "root timestamp snapshot targets channel")
		for _, key := range []string{"channelMetadata", "target", "assignment", "evidence"} {
			if releaseFields(object[key], "path sha256 length") == nil {
				return false
			}
		}
		targetName := strings.TrimPrefix(channel.Target.Path, "targets/")
		prefix, suffix, hasSuffix := strings.Cut(targetName, ".")
		if releaseFields(object["metadata"], "root timestamp snapshot targets channel") == nil || channel.Channel == "" || seen[channel.Channel] ||
			channel.RoleVersion < 1 || channel.PromotionOrdinal < 1 || channel.PromotionOrdinal > policy.MaxOrdinal ||
			channel.Metadata.Root != inv.Root.Path || channel.Metadata.Timestamp != inv.Timestamp.Path ||
			channel.Metadata.Snapshot != inv.Snapshot.Path || channel.Metadata.Targets != inv.Targets.Path ||
			channel.Metadata.Channel != channel.ChannelMetadata.Path || channel.ChannelMetadata.Path != fmt.Sprintf("metadata/%d.%s.json", channel.RoleVersion, channel.Channel) ||
			!hasSuffix || prefix != channel.Target.SHA256 || channel.Target.Path != "targets/"+prefix+"."+suffix ||
			channel.Assignment.Path != fmt.Sprintf("assignments/%s/%s.assignment.json", channel.Channel, filepath.Base(channel.Target.Path)) ||
			channel.Evidence.Path != "evidence/"+channel.Evidence.SHA256+".json" ||
			releaseValue[string](object["channel"]) != channel.Channel || releaseValue[int64](object["roleVersion"]) != channel.RoleVersion ||
			releaseValue[int64](object["promotionOrdinal"]) != channel.PromotionOrdinal {
			return false
		}
		for _, key := range []string{"root", "timestamp", "snapshot", "targets", "channel"} {
			if releaseValue[string](metadata[key]) == "" {
				return false
			}
		}
		seen[channel.Channel] = true
	}
	return true
}

func validFileRecord(record releaseFileRecord, maxBytes int64) bool {
	if record.Path == "" || strings.ContainsAny(record.Path, "\\:\x00") || strings.HasPrefix(record.Path, "/") ||
		record.Length < 1 || record.Length > maxBytes || len(record.SHA256) != 64 || !lowerHex(record.SHA256) {
		return false
	}
	for _, part := range strings.Split(record.Path, "/") {
		if part == "" || part == "." || part == ".." {
			return false
		}
	}
	return true
}

func readInventoryPath(root, path string, limit int64) ([]byte, error) {
	root, err := filepath.Abs(root)
	if err != nil {
		return nil, ErrUnavailable
	}
	path, err = filepath.Abs(path)
	if err != nil {
		return nil, ErrUnavailable
	}
	rel, err := filepath.Rel(root, path)
	if err != nil || rel == "." || filepath.IsAbs(rel) || rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		return nil, ErrUnavailable
	}
	current := root
	var initial os.FileInfo
	for _, part := range strings.Split(rel, string(filepath.Separator)) {
		current = filepath.Join(current, part)
		info, err := os.Lstat(current)
		if err != nil || info.Mode()&os.ModeSymlink != 0 {
			return nil, ErrUnavailable
		}
		if current != path && !info.IsDir() || current == path && !info.Mode().IsRegular() {
			return nil, ErrUnavailable
		}
		if current == path {
			initial = info
		}
	}
	f, err := os.Open(path)
	if err != nil {
		return nil, ErrUnavailable
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || initial == nil || !info.Mode().IsRegular() || !os.SameFile(initial, info) || info.Size() < 1 || info.Size() > limit {
		return nil, ErrUnavailable
	}
	data, err := io.ReadAll(io.LimitReader(f, limit+1))
	if err != nil || int64(len(data)) != info.Size() || int64(len(data)) > limit {
		return nil, ErrUnavailable
	}
	return data, nil
}

func inventoryPaths(root string, records map[string]releaseFileRecord) error {
	wanted := make(map[string]bool, len(records)+1)
	wanted["inventory-v1.json"] = true
	for path := range records {
		wanted[filepath.FromSlash(path)] = true
	}
	count := 0
	err := filepath.WalkDir(root, func(path string, entry os.DirEntry, err error) error {
		if err != nil {
			return ErrUnavailable
		}
		if path == root {
			return nil
		}
		info, err := os.Lstat(path)
		if err != nil || info.Mode()&os.ModeSymlink != 0 {
			return ErrUnavailable
		}
		if entry.IsDir() {
			return nil
		}
		rel, err := filepath.Rel(root, path)
		if err != nil || !wanted[rel] {
			return ErrUnavailable
		}
		count++
		return nil
	})
	if err != nil || count != len(wanted) {
		return ErrUnavailable
	}
	return nil
}

func tufMetadataVersion(raw []byte) (int64, error) {
	if !uniqueJSON(raw) {
		return 0, ErrUnavailable
	}
	var envelope struct {
		Signed struct {
			Version int64 `json:"version"`
		} `json:"signed"`
	}
	if err := json.Unmarshal(raw, &envelope); err != nil || envelope.Signed.Version < 1 {
		return 0, ErrUnavailable
	}
	return envelope.Signed.Version, nil
}
