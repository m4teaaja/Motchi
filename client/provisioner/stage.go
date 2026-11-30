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
	mu                  sync.Mutex
	dir, path           string
	file                *os.File
	unpinDir, unpinRoot func()
	ready               Ready
	readyAt, expires    time.Time
	monotonicDeadline   time.Time
	revalidate          func(time.Time) error
	now                 func() time.Time
	closed, consumed    bool
}

func createStage(ctx context.Context, root, digest string) (*stagedFile, error) {
	unpinRoot, err := pinStageRoot(ctx, root)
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

func (s *stagedFile) close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.closed = true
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

func (a *StagedArtifact) Claim() (Ready, error) {
	if a != nil && a.state != nil {
		a.owner.mu.Lock()
		defer a.owner.mu.Unlock()
		s := a.state
		s.mu.Lock()
		defer s.mu.Unlock()
		now := s.now()
		monoNow := time.Now()
		remaining := s.monotonicDeadline.Sub(monoNow).Truncate(time.Millisecond)
		valid := s.revalidate == nil || s.revalidate(now) == nil
		if !a.owner.closed && !s.closed && !s.consumed && valid && remaining >= time.Millisecond && now.Before(s.expires) {
			s.consumed = true
			ready := s.ready
			ready.ValidFor = remaining
			return ready, nil
		}
	}
	return Ready{}, failure(StageVerifyArtifact, CodeStartFailed, errors.New("handoff unavailable"))
}

func (a *StagedArtifact) Close() error {
	if a == nil || a.state == nil {
		return nil
	}
	return a.owner.closeStage(a.state)
}
