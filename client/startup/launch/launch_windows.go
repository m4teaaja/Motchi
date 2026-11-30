//go:build windows

// Package launch is the fail-closed Windows shell boundary for owned startup.
package launch

import "errors"

// ErrDisabled remains in force until Windows qualification demonstrates that
// process creation executes the exact image verified by the shell.
var ErrDisabled = errors.New("verified Windows image execution is not qualified")

// Child has no process handles while launch is disabled.
type Child struct{}

// StartVerified has no entry point for a caller-supplied path or capability.
// Enable only with a shell-owned capability, protected staging, and an
// independently reviewed Windows exact-image and child-lifecycle proof.
func StartVerified() (*Child, error) { return nil, ErrDisabled }
