package repository

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

const bootstrapMarkerName = "bootstrap-v1.json"

var ErrBootstrap = errors.New("QA root bootstrap already claimed or incomplete")

type bootstrapIntent struct {
	Schema            int               `json:"schema"`
	RootSHA256        string            `json:"rootSha256"`
	ArtifactSHA256    string            `json:"artifactSha256"`
	ArtifactLength    int64             `json:"artifactLength"`
	EvidenceSHA256    string            `json:"evidenceSha256"`
	SourceCommit      string            `json:"sourceCommit"`
	DisplayVersion    string            `json:"displayVersion"`
	RuntimeABI        policy.RuntimeABI `json:"runtimeAbi"`
	Profile           string            `json:"profile"`
	MinOSBuild        int               `json:"minOsBuild"`
	Expires           string            `json:"expires"`
	Versions          Versions          `json:"versions"`
	RoleVersion       int64             `json:"roleVersion"`
	PromotionOrdinal  int64             `json:"promotionOrdinal"`
	ApplicabilityEnds string            `json:"applicabilityEnds"`
	ApprovalReference string            `json:"approvalReference"`
	Output            string            `json:"output"`
}

// ClaimQABootstrap fences a first Dev export to one disposable root and one
// exact request. It records an owner-only intent before writing the repository.
// An interrupted write may retry only the same request to the same destination.
func ClaimQABootstrap(keyDirectory string, root []byte, req Request, approvalReference, output string) error {
	if keyDirectory == "" || len(root) == 0 || req.Environment != policy.Test || req.Previous != nil ||
		len(req.Artifact) == 0 || len(req.Evidence) == 0 || len(req.Profiles) != 1 ||
		len(req.Channels) != 1 || req.Channels[0].Channel != policy.Dev || output == "" ||
		!validApproval(policy.Dev, Approval{Role: "automation-dev", Reference: approvalReference}) {
		return ErrInvalid
	}
	if err := RestrictQADirectory(keyDirectory); err != nil {
		return err
	}
	absoluteOutput, err := filepath.Abs(output)
	if err != nil {
		return err
	}
	absoluteOutput = filepath.Clean(absoluteOutput)
	if _, err = os.Lstat(absoluteOutput); err == nil {
		return ErrImmutable
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	ch := req.Channels[0]
	intent := bootstrapIntent{Schema: 1, RootSHA256: policy.Digest(root), ArtifactSHA256: policy.Digest(req.Artifact),
		ArtifactLength: int64(len(req.Artifact)), EvidenceSHA256: policy.Digest(req.Evidence), SourceCommit: req.SourceCommit,
		DisplayVersion: req.DisplayVersion, RuntimeABI: req.RuntimeABI, Profile: req.Profiles[0], MinOSBuild: req.MinOSBuild,
		Expires: req.Expires.UTC().Format(time.RFC3339), Versions: req.Versions, RoleVersion: ch.RoleVersion,
		PromotionOrdinal: ch.PromotionOrdinal, ApplicabilityEnds: ch.ApplicabilityExpiresAt.UTC().Format(time.RFC3339),
		ApprovalReference: approvalReference, Output: absoluteOutput}
	raw, err := json.Marshal(intent)
	if err != nil {
		return ErrInvalid
	}
	raw = append(raw, '\n')
	marker := filepath.Join(keyDirectory, bootstrapMarkerName)
	file, err := os.OpenFile(marker, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err == nil {
		writeErr := func() error {
			if _, e := file.Write(raw); e != nil {
				return e
			}
			if e := file.Sync(); e != nil {
				return e
			}
			return file.Close()
		}()
		if writeErr != nil {
			_ = file.Close()
			_ = os.Remove(marker)
			return writeErr
		}
		return RestrictQADirectory(keyDirectory)
	}
	if !errors.Is(err, os.ErrExist) {
		return err
	}
	if err = RestrictQADirectory(keyDirectory); err != nil {
		return err
	}
	info, err := os.Lstat(marker)
	if err != nil || !info.Mode().IsRegular() || info.Mode()&os.ModeSymlink != 0 || info.Size() > 4096 {
		return ErrBootstrap
	}
	existing, err := os.ReadFile(marker)
	if err != nil || !uniqueJSON(existing) || !bytes.Equal(existing, raw) {
		return ErrBootstrap
	}
	decoder := json.NewDecoder(bytes.NewReader(existing))
	decoder.DisallowUnknownFields()
	var saved bootstrapIntent
	if decoder.Decode(&saved) != nil || decoder.Decode(new(any)) != io.EOF || saved.Schema != 1 {
		return ErrBootstrap
	}
	return nil
}
