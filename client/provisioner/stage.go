package provisioner

import (
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sync"
	"time"
)

type stagedFile struct {
	mu                   sync.Mutex
	dir, path            string
	file                 *os.File
	unpinDir, unpinRoot  func()
	ready                Ready
	readyAt, expires     time.Time
	revalidate           func(context.Context, time.Time) error
	now                  func() time.Time
	closed, consumed     bool
	sealed, relinquished bool
}

func createStage(ctx context.Context, root, digest string) (*stagedFile, error) {
	root, unpinRoot, err := pinStageRootResolved(ctx, root)
	if err != nil {
		return nil, fmt.Errorf("pin staging root: %w", err)
	}
	s := &stagedFile{dir: filepath.Join(root, digest), unpinRoot: unpinRoot}
	if err := makeStageDir(s.dir); err != nil {
		unpinRoot()
		return nil, fmt.Errorf("create staging directory: %w", err)
	}
	s.unpinDir, err = pinStageDir(s.dir)
	if err != nil {
		return s, fmt.Errorf("pin staging directory: %w", err)
	}
	path := filepath.Join(s.dir, "runtime.part")
	s.file, err = openStage(path)
	if s.file != nil {
		s.path = path
	}
	if err != nil {
		return s, fmt.Errorf("open staging file: %w", err)
	}
	return s, nil
}

var createStageFunc = createStage

// Read at most the signed length plus a sentinel, through the same handle
// used for the writes. A reachability check rejects staging name replacement.
func (s *stagedFile) read(size int64) ([]byte, error) {
	if _, err := s.file.Seek(0, io.SeekStart); err != nil {
		return nil, failure(StageVerifyArtifact, CodeStaging, err)
	}
	data, err := io.ReadAll(io.LimitReader(s.file, size+1))
	if err != nil {
		return nil, failure(StageVerifyArtifact, CodeStaging, err)
	}
	if int64(len(data)) != size {
		return nil, failure(StageVerifyArtifact, CodeSizeMismatch, nil)
	}
	if err := checkStageFile(s.file); err != nil {
		return nil, failure(StageVerifyArtifact, CodeStaging, err)
	}
	opened, statErr := s.file.Stat()
	named, pathErr := os.Lstat(s.path)
	if statErr != nil || pathErr != nil || !named.Mode().IsRegular() || !os.SameFile(opened, named) {
		return nil, failure(StageVerifyArtifact, CodeStaging, errors.New("staging identity changed"))
	}
	return data, nil
}

// seal replaces the writable download handle with a read-only, deny-write and
// deny-delete handle before an offer can be published. The shell acquires its
// own overlapping read handle at launch and rechecks the digest at that
// boundary. The platform implementation preserves file identity across the
// close/reopen transition and fails closed if the name was replaced.
func (s *stagedFile) seal() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed || s.consumed || s.file == nil || s.path == "" {
		return failure(StageVerifyArtifact, CodeStaging, errors.New("staging file cannot be sealed"))
	}
	sealed, err := sealStageFile(s.file, s.path)
	if err != nil {
		return failure(StageVerifyArtifact, CodeStaging, err)
	}
	s.file = sealed
	s.sealed = true
	return nil
}

// relinquish closes the helper's deny-delete custody handles without deleting
// the staged image. The native supervisor may remove only this exact scoped
// image after its verified child exits.
func (s *stagedFile) relinquish() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed || !s.consumed || !s.sealed || s.file == nil || s.path == "" || s.dir == "" {
		return failure(StageVerifyArtifact, CodeStaging, errors.New("staging custody cannot be relinquished"))
	}
	if err := checkStageFile(s.file); err != nil {
		return failure(StageVerifyArtifact, CodeStaging, err)
	}
	opened, statErr := s.file.Stat()
	named, pathErr := os.Lstat(s.path)
	if statErr != nil || pathErr != nil || !named.Mode().IsRegular() || !os.SameFile(opened, named) {
		return failure(StageVerifyArtifact, CodeStaging, errors.New("staging identity changed before relinquishment"))
	}
	if err := s.file.Close(); err != nil {
		s.file = nil
		return failure(StageVerifyArtifact, CodeStaging, err)
	}
	s.file = nil
	if s.unpinDir != nil {
		s.unpinDir()
		s.unpinDir = nil
	}
	if s.unpinRoot != nil {
		s.unpinRoot()
		s.unpinRoot = nil
	}
	s.relinquished = true
	return nil
}

func (s *stagedFile) close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.closed = true
	if s.relinquished {
		return nil
	}
	var fileErr error
	if s.file != nil {
		fileErr = s.file.Close()
		s.file = nil
	}
	if s.path != "" {
		err := os.Remove(s.path)
		if err != nil && !errors.Is(err, os.ErrNotExist) {
			return errors.Join(fileErr, err)
		}
		s.path = ""
	}
	if s.unpinDir != nil {
		s.unpinDir()
		s.unpinDir = nil
	}
	if s.dir != "" {
		err := os.Remove(s.dir)
		if err != nil && !errors.Is(err, os.ErrNotExist) {
			return errors.Join(fileErr, err)
		}
		s.dir = ""
	}
	if s.unpinRoot != nil {
		s.unpinRoot()
		s.unpinRoot = nil
	}
	return fileErr
}

// StagedArtifact is an opaque, copy-safe provider result. Claim consumes
// metadata only. No path, handle or execution authority crosses this API.
type StagedArtifact struct {
	state *stagedFile
	owner *Coordinator
}

func (a *StagedArtifact) Handoff() Ready {
	if a == nil || a.state == nil {
		return Ready{}
	}
	return a.state.ready
}

func (a *StagedArtifact) Claim(ctx context.Context) (Ready, error) {
	if a == nil || a.state == nil {
		return Ready{}, failure(StageVerifyArtifact, CodeStartFailed, errors.New("handoff unavailable"))
	}
	s := a.state
	// Revalidate before taking the coordinator lock, with the caller's bounded
	// context, so a blocked or slow trusted-store snapshot cannot hold the
	// coordinator hostage while a cancellation waits for the lock.
	if s.revalidate != nil {
		if err := s.revalidate(ctx, s.now()); err != nil {
			return Ready{}, failure(StageVerifyArtifact, CodeStartFailed, err)
		}
	}
	a.owner.mu.Lock()
	defer a.owner.mu.Unlock()
	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.now()
	if !a.owner.closed && !s.closed && !s.consumed && now.Before(s.expires) {
		s.consumed = true
		return s.ready, nil
	}
	return Ready{}, failure(StageVerifyArtifact, CodeStartFailed, errors.New("handoff unavailable"))
}

func (a *StagedArtifact) Close() error {
	if a == nil || a.state == nil {
		return nil
	}
	a.owner.mu.Lock()
	ownedByPipe := a.owner.pipe != nil && a.owner.staged == a.state
	a.owner.mu.Unlock()
	if ownedByPipe {
		return &CleanupFailure{Err: errors.New("staging belongs to the Pipe run")}
	}
	return a.owner.closeStage(a.state)
}
