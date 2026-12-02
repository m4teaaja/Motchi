//go:build !windows

package service_test

import (
	"errors"
	"os/exec"
)

func prepareServiceProcess(*exec.Cmd) {}

func interruptServiceProcess(*exec.Cmd) error {
	return errors.New("graceful CLI process signaling is only qualified on Windows")
}
