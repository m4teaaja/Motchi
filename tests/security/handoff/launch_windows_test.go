package handoff_test

import (
	"errors"
	"testing"

	"github.com/m4teaaja/Motchi/client/startup/launch"
)

func TestWindowsLaunchRemainsDisabled(t *testing.T) {
	if child, err := launch.StartVerified(); child != nil || !errors.Is(err, launch.ErrDisabled) {
		t.Fatalf("launch did not fail closed: child=%v error=%v", child, err)
	}
}
