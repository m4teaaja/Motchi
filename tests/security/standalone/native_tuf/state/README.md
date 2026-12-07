# Native TUF in-memory state qualification

This test-only component mirrors the pure state decisions in Go
`release/policy/state.go` after a verifier/provider has authenticated metadata.
It accepts exact Go `State`, `ClockPolicy`, and parity `Verified` JSON shapes.
Every operation also receives the requested environment explicitly. `now` is
passed to every operation as its operation-local Go clock sample in Unix
nanoseconds; it does not invent a clock value. Shared role floors,
per-channel ordinal/identity continuity, applicability companion expiry,
exact same-ordinal identity, and consecutive authenticated root rotation are
handled without crypto.

The root rotation result is supplied only by the metadata provider after both
root thresholds have authenticated the consecutive transition. This component
checks the prior identity and version continuity, then commits the root and
trusted-time floor together. It does not enroll a root.

The test model is in-memory only. It does not qualify locks, concurrent
transactions, durable atomic publication, torn writes, corrupt/missing state,
Windows paths/ACLs, or cross-process behavior. Rejections return the original
JSON state unchanged. This state slice is not wired to shipping targets or
product persistence.

`oracle_vectors.json` contains disposable inputs and the expected selected
results produced by Go `TestNativeVerifierParityCorpus`. The separate
`authenticated` member models the already-authenticated provider output and
is consumed as input by this state-only test; expected results are used only
for comparison.

## Coverage limits

The pure state test verifies that a consecutive authenticated root rotation
commits under the persisted state's environment and that a later wrong-host
preflight rejection retains that committed state. The composed post-rotation
rejection path is **NOT_RUN**: the current Go parity oracle compares against
pre-rotation state bytes for rejected cases. Extending that fixture is
cross-owner work for S05 and is not included here. Likewise, the missing
assignment-custom check currently has a local error-classification
self-check, but no signed Go/native parity vector; adding that vector requires
the S05-owned fixture and review.
