//go:build windows

package main

import (
	"os"

	"github.com/m4teaaja/Motchi/client/provisioner"
)

func main() {
	if provisioner.RunStandaloneHelperProcess() != nil {
		os.Exit(1)
	}
}
