# MOT-001 helper-hardening next step

**Branch:** `codex/mot-001-hardening-next`  
**Baseline:** `06d28862538a1160db9c280ffe8564a30c9b3ce1`  
**Scope:** repair the exact-head dependency-check regression reported by CI run #81, then record the bounded helper-hardening disposition. No helper, verifier, contract, policy, trust state, runtime, PLAN, service, or production setting changed.

## Change

`tests/security/handoff/native_verifier_test.cpp` included `synthetic_verifier.hpp` by an unresolved basename. The native-qa CMake target declared its own include directory, but the repository dependency scanner deliberately resolves quoted includes relative to the source file (or approved public include roots) and reported the unresolved edge in both Linux and Windows Go jobs and the dependency-graph job.

Changed the include to the source-relative path `../../../client/provisioner/native-qa/synthetic_verifier.hpp`. The real header is now explicit to both the compiler and dependency scanner. No policy rule or hardening gate was weakened.

## Verification

The locked Go 1.27.4 executable matched SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`; toolchain lock archive digest is `178ab98950ac69ab25069307dc6ade79f3816e414cce95b4da166a115cde1e7e`.

With `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`:

| Check | Result |
| --- | --- |
| `go run ./build/ci/foundation/foundationcheck selftest` | **PASS**, 32 cases, 0 failures |
| `go test -count=1 -run '^TestRepositoryDependencies$' ./build/ci/foundation/foundationcheck` | **PASS** |
| `go run ./build/ci/foundation/foundationcheck deps -root .` | **PASS**, 941 inputs, 0 violations, 0 reviewed exceptions |
| `git diff --check` | **PASS** |

The exact Go 1.27.4 binary used for the successful checks was the verified local toolchain. Initial attempts with bare `go` were **NOT_RUN** because Go was not on this shell's PATH; they were rerun successfully with the pinned executable. A fresh CMake dependency-graph run was **NOT_RUN** because this worktree has no configured Windows CMake build directory; the reported scanner regression was checked with the focused repository dependency test and `deps` command.

## MOT-001 disposition

- The recorded Go 1.27.4 helper still fails the required genuine CFG and CET checks. External linking cannot add compiler-inserted Go indirect-call checks; editing PE metadata would not satisfy the gate.
- The pinned MSVC feasibility probe passed CFG/CET on its own C++ artifact. It does not implement the helper's provisioning, verification, enrollment, cancellation, or staging behavior, so it is not helper qualification.
- ADR-005's 2026-12-02 amendment approves development and qualification of a Motchi-owned C++20 verifier for the bounded Windows TUF profile. It explicitly keeps Go TUF and Motchi policy active until independent qualification and a separate authorized cutover. The native verifier remains test-only; its parity, state, exact-package Q01/Q10/Q12, dependency provenance/SBOM, helper lifecycle, and signed inventory prerequisites are not all closed.

Accordingly, this change fixes the actionable exact-head CI regression but does not advance the helper-hardening gate. The next helper migration work must stay on the approved S09 verifier-qualification path, produce exact-candidate evidence, and receive independent review before cutover. No owner decision is needed to preserve the failing hardening gate; the remaining cutover is separately authorized only after the recorded qualifications pass. Canonical and distribution gates remain unchanged.

## Provenance and recovery

The include-path correction is independently authored in the Motchi product repository. No reference repository code, binaries, or production material was used. Revert the single include edit and this handoff to roll back this branch's work. No commit or push was made.
