// Command evidencecheck validates a CI evidence record against contracts/artifact/evidence-v1 (used by
// the ci-gate job on the record it generates). Test tooling only; never packaged.
package main

import (
	"fmt"
	"os"

	"github.com/m4teaaja/Motchi/tests/contract/artifact"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: evidencecheck <evidence.json>")
		os.Exit(2)
	}
	raw, err := os.ReadFile(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	if err := artifact.ValidateEvidence(raw); err != nil {
		fmt.Fprintf(os.Stderr, "evidence rejected: %v\n", err)
		os.Exit(1)
	}
	fmt.Println("evidence: valid (contracts/artifact/evidence-v1)")
}
