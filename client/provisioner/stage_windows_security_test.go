//go:build windows

package provisioner

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func TestUnpinnableAncestorIsRejectedWithoutPathFallback(t *testing.T) {
	root := filepath.Join(os.TempDir(), "Motchi-pin-test", "child")
	var reached []string
	release, err := pinStageRootUsing(context.Background(), root, func(path string) (func(), error) {
		reached = append(reached, path)
		if len(reached) == 2 {
			return nil, os.ErrPermission
		}
		return func() {}, nil
	})
	if err == nil || !errors.Is(err, os.ErrPermission) {
		t.Fatalf("unpinnable ancestor accepted: %v", err)
	}
	if release != nil {
		t.Fatal("rejected root returned live pins")
	}
	if len(reached) != 2 {
		t.Fatalf("continued pathname traversal after failed pin: %v", reached)
	}
}
