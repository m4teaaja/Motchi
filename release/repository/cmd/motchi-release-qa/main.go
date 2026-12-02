// motchi-release-qa creates disposable TUF keys and local/test repository
// exports. It has no production environment or publication command.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
	repository "github.com/m4teaaja/Motchi/release/repository"
)

func main() {
	if len(os.Args) < 2 {
		fail("usage: motchi-release-qa <keygen|author> [flags]")
	}
	var err error
	switch os.Args[1] {
	case "keygen":
		err = keygen(os.Args[2:])
	case "author":
		err = author(os.Args[2:])
	default:
		fail("unsupported command")
	}
	if err != nil {
		fail(err.Error())
	}
}

func keygen(args []string) error {
	flags := flag.NewFlagSet("keygen", flag.ContinueOnError)
	output := flags.String("out", "", "new directory for disposable QA keys")
	rootDays := flags.Int("root-days", 45, "disposable root lifetime in days")
	if err := flags.Parse(args); err != nil {
		return err
	}
	if *output == "" || *rootDays < 1 || *rootDays > 365 {
		return errors.New("keygen requires -out and root-days from 1 to 365")
	}
	if err := requireUntrackedOrExternal(*output); err != nil {
		return err
	}
	now := time.Now().UTC().Truncate(time.Second)
	bundle, err := repository.NewQABundle(now, now.Add(time.Duration(*rootDays)*24*time.Hour))
	if err != nil {
		return err
	}
	if err = repository.WriteQABundle(*output, bundle); err != nil {
		return err
	}
	fmt.Printf("created disposable QA trust at %s (root sha256 %s)\n", filepath.Clean(*output), policy.Digest(bundle.Root))
	return nil
}

func author(args []string) error {
	flags := flag.NewFlagSet("author", flag.ContinueOnError)
	keysDir := flags.String("keys", "", "disposable QA key directory")
	artifactPath := flags.String("artifact", "", "exact standalone runtime bytes")
	evidencePath := flags.String("evidence", "", "exact CI plus Q01/Q12 evidence JSON")
	output := flags.String("out", "", "new local/test repository directory")
	channel := flags.String("channel", "dev", "only dev is available from the QA CLI")
	commit := flags.String("source-commit", "", "full lowercase source commit")
	display := flags.String("display-version", "", "display-only SemVer")
	version := flags.Int64("version", 0, "strictly increasing TUF role version")
	ordinal := flags.Int64("ordinal", 0, "reserved environment-wide promotion ordinal")
	minMinor := flags.Int("abi-min-minor", 0, "minimum Runtime V1 minor")
	maxMinor := flags.Int("abi-max-minor", 0, "maximum Runtime V1 minor")
	expires := flags.String("expires", "", "TUF role expiry in UTC RFC3339 whole seconds")
	appExpires := flags.String("applicability-expires", "", "signed assignment applicability expiry in UTC RFC3339 whole seconds")
	approvalRef := flags.String("approval-reference", "", "QA Dev eligibility reference")
	previousPath := flags.String("previous", "", "prior signed repository export (required after bootstrap)")
	bootstrap := flags.Bool("bootstrap", false, "explicitly create the first repository for this QA root")
	if err := flags.Parse(args); err != nil {
		return err
	}
	if *channel != "dev" {
		return errors.New("QA CLI supports Dev only; Beta and Stable require an injected owner approval gate")
	}
	if *keysDir == "" || *artifactPath == "" || *evidencePath == "" || *output == "" || *commit == "" || *display == "" ||
		*version < 1 || *ordinal < 1 || *approvalRef == "" {
		return errors.New("author is missing a required input")
	}
	if *bootstrap == (*previousPath != "") {
		return errors.New("choose exactly one of -bootstrap for the first QA publication or -previous for a signed prior export")
	}
	exp, err := parseUTC(*expires)
	if err != nil {
		return errors.New("invalid -expires; require RFC3339 UTC whole seconds")
	}
	app, err := parseUTC(*appExpires)
	if err != nil {
		return errors.New("invalid -applicability-expires; require RFC3339 UTC whole seconds")
	}
	if err = repository.RestrictQADirectory(*keysDir); err != nil {
		return fmt.Errorf("QA key directory permission check failed: %w", err)
	}
	root, err := readBounded(filepath.Join(*keysDir, "root.json"), 1<<20)
	if err != nil {
		return err
	}
	artifact, err := readBounded(*artifactPath, policy.MaxArtifactBytes)
	if err != nil {
		return err
	}
	evidence, err := readBounded(*evidencePath, 65536)
	if err != nil {
		return err
	}
	keys, threshold, err := loadKeySet(*keysDir)
	if err != nil {
		return err
	}
	gate := devApproval{reference: *approvalRef}
	now := time.Now().UTC().Truncate(time.Second)
	author := repository.Author{Root: root, Keys: keys, Threshold: threshold, Now: func() time.Time { return now }, Approver: gate}
	var previous *repository.Export
	if *previousPath != "" {
		previous, err = repository.Load(*previousPath)
		if err != nil {
			return fmt.Errorf("load previous signed repository: %w", err)
		}
	}
	req := repository.Request{Environment: policy.Test, Artifact: artifact, LogicalName: "motchi-standalone-windows-x64.exe", DisplayVersion: *display,
		SourceCommit: *commit, RuntimeABI: policy.RuntimeABI{Major: 1, MinMinor: *minMinor, MaxMinor: *maxMinor},
		Profiles: []string{"standalone-dev-windows-x64"}, MinOSBuild: 22000, Expires: exp,
		Versions: repository.Versions{Timestamp: *version, Snapshot: *version, Targets: *version}, Evidence: evidence,
		Channels: []repository.ChannelRequest{{Channel: policy.Dev, RoleVersion: *version, PromotionOrdinal: *ordinal, ApplicabilityExpiresAt: app}}, Previous: previous}
	export, err := author.Create(context.Background(), req)
	if err != nil {
		return err
	}
	if *bootstrap {
		if err = repository.ClaimQABootstrap(*keysDir, root, req, *approvalRef, *output); err != nil {
			return fmt.Errorf("claim disposable QA root bootstrap: %w", err)
		}
	}
	if err = export.Write(*output); err != nil {
		return err
	}
	row := export.Index.Channels[0]
	fmt.Printf("created local/test Dev inventory at %s\nroot sha256 %s\ntarget sha256 %s length %d\nassignment sha256 %s\nevidence sha256 %s\n",
		filepath.Clean(*output), export.Index.Root.SHA256, row.Target.SHA256, row.Target.Length, row.Assignment.SHA256, row.Evidence.SHA256)
	return nil
}

type devApproval struct{ reference string }

func (g devApproval) Approve(_ context.Context, req repository.ApprovalRequest) (repository.Approval, error) {
	if req.Channel != policy.Dev || req.Environment != policy.Test || g.reference == "" {
		return repository.Approval{}, repository.ErrApproval
	}
	return repository.Approval{Role: "automation-dev", Reference: g.reference}, nil
}

func loadKeySet(dir string) (repository.KeySet, map[string]int, error) {
	counts := map[string]int{"root": 3, "timestamp": 1, "snapshot": 1, "targets": 3, "stable": 1, "beta": 1, "dev": 1}
	keys := make(repository.KeySet, len(counts))
	for role, count := range counts {
		for i := 1; i <= count; i++ {
			name := fmt.Sprintf("%s-%d.pem", role, i)
			raw, err := readBounded(filepath.Join(dir, name), 16<<10)
			if err != nil {
				return nil, nil, err
			}
			signer, err := repository.LoadEd25519Signer(raw)
			if err != nil {
				return nil, nil, fmt.Errorf("invalid QA signer for role %s", role)
			}
			keys[role] = append(keys[role], signer)
		}
	}
	threshold := map[string]int{"stable": 1, "beta": 1, "dev": 1}
	return keys, threshold, nil
}

func readBounded(path string, maxBytes int64) ([]byte, error) {
	info, err := os.Stat(path)
	if err != nil {
		return nil, err
	}
	if !info.Mode().IsRegular() || info.Size() < 1 || info.Size() > maxBytes {
		return nil, repository.ErrInvalid
	}
	return os.ReadFile(path)
}

func parseUTC(raw string) (time.Time, error) {
	t, err := time.Parse(time.RFC3339, raw)
	if err != nil || !strings.HasSuffix(raw, "Z") || t.Nanosecond() != 0 {
		return time.Time{}, repository.ErrInvalid
	}
	return t.UTC(), nil
}

func requireUntrackedOrExternal(path string) error {
	rootRaw, err := exec.Command("git", "rev-parse", "--show-toplevel").Output()
	if err != nil {
		return errors.New("cannot establish Git workspace for QA key location")
	}
	root := strings.TrimSpace(string(rootRaw))
	absolute, err := filepath.Abs(path)
	if err != nil {
		return err
	}
	relative, err := filepath.Rel(root, absolute)
	if err != nil || relative == "." {
		return errors.New("QA key directory must be outside tracked source paths")
	}
	if relative == ".." || strings.HasPrefix(relative, ".."+string(filepath.Separator)) || filepath.IsAbs(relative) {
		return nil // caller-selected external, locally secured directory
	}
	clean := filepath.ToSlash(relative)
	if !strings.HasPrefix(clean, "out/") {
		return errors.New("QA key directory inside the workspace must be under ignored out/")
	}
	check := exec.Command("git", "-C", root, "check-ignore", "-q", "--", filepath.FromSlash(clean))
	if err = check.Run(); err != nil {
		return errors.New("QA key directory is not ignored by Git")
	}
	return nil
}

func fail(message string) {
	fmt.Fprintln(os.Stderr, message)
	os.Exit(2)
}
