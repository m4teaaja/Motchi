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

## Exact-candidate recheck · 2026-12-04

**Status: BLOCKED.** The active standalone Go helper fails the required PE hardening gate. The approved Go 1.27.4 build offers no supported way to emit the required CFG checks in Go code. The pinned Windows build also emits no CET shadow-stack compatibility declaration.

| Worktree and scope | Record |
| --- | --- |
| Assigned branch | `codex/mot-001-cfg-cet-evidence`, isolated worktree `mot-001-cfg-cet-evidence` |
| Baseline and tested source | `f3b7d537d178905a30c9c33950a92beb6b33b712`, verified against local and remote `codex/integration-development-candidate` before work |
| Tracked change | This handoff only. Independently authored from Motchi's source, exact CI evidence, the pinned Go distribution, and Microsoft documentation. No reference material was imported. |
| Rollback | Revert the handoff commit. Local evidence remains under ignored `out/mot-001/`. |

### Hosted CI on the exact candidate

**FAIL.** Run [47342968452](https://github.com/m4teaaja/Motchi/actions/runs/47342968452), job [145075274270](https://github.com/m4teaaja/Motchi/actions/runs/47342968452/job/145075274270), compiled the exact candidate. The `windows-native` job passed 91 of 92 tests. `foundation_pe_hardening` alone failed and named both missing properties for `motchi_provisioner.exe`. The rejected fixture passed. The Windows job and required `ci-gate` failed. All other jobs passed. The hosted Windows evidence archive contains JUnit and toolchain identity, so local executable hashes below identify local builds.

Run [47378105198](https://github.com/m4teaaja/Motchi/actions/runs/47378105198) belongs to `994d29043dd544a2db389addcfa70c0669f6855f` on `codex/svc-03-committed-header-fix`. GitHub's artifact metadata binds each run to its respective source SHA.

### Local focused verification

Local Windows 11 x64 build `26100.9974` used locked Go 1.27.4, MSVC 19.44.35230.0, toolset 14.44.35207, SDK 10.0.26100.0, CMake 3.31.6-msvc6 and Ninja 1.12.1. The Go archive and executable matched `build/toolchains/toolchain-lock.json`. The strict configure reported `matches_lock: true`. Build commands ran with `GOENV=off`, `GOWORK=off`, `GOPROXY=off`, `GOSUMDB=off`, a worktree-local Go build cache, and the default isolated QA profile with an empty enrollment digest.

From the worktree root in the pinned MSVC x64 tool environment:

```powershell
$go = Join-Path (Get-Location) 'out/mot-001/go/bin/go.exe'
pwsh -NoProfile -File build/ci/foundation/build-standalone-helper.ps1 -RepositoryRoot . -GoExecutable $go -OutputExecutable out/mot-001/active/motchi_provisioner.exe -IdentityHeader out/mot-001/active/motchi_helper_identity.hpp
cmake --preset windows-msvc-release -B out/mot-001/build "-DMOTCHI_GO_EXECUTABLE=$go"
cmake --build out/mot-001/build --target startup_helper_pair_smoke contract_pe_rejected_fixture
ctest --test-dir out/mot-001/build --output-on-failure --output-junit mot-001-ctest.xml -R '^foundation_pe_hardening(_rejects_fixture)?$'
pwsh -NoProfile -File build/ci/foundation/check-pe-hardening.ps1 -Directory out/mot-001/active
dumpbin.exe /nologo /headers /loadconfig out/mot-001/active/motchi_provisioner.exe
& $go tool objdump -s '^net/http\.send$' out/mot-001/active/motchi_provisioner.exe
$env:GOTOOLCHAIN = 'local'
$env:GOOS = 'windows'
$env:GOARCH = 'amd64'
$env:CGO_ENABLED = '0'
& $go build -mod=readonly -trimpath -buildvcs=false -ldflags '-linkmode=external' -o out/mot-001/active/external-probe.exe ./client/provisioner/cmd/standalone-helper
```

| Check | Result |
| --- | --- |
| Strict configure, focused CMake build and direct script build | **PASS.** The direct helper, CMake ship helper and test-directory copy had identical SHA-256 `740a78baf6114159eff0ce3e0b01b55b9355a133b0a50f3096e8744660703a62`, 14,632,448 bytes. |
| Existing `foundation_pe_hardening` and direct scanner | **FAIL.** Both reported `FAIL motchi_provisioner.exe: missing Control Flow Guard; CET shadow stack compat`. The direct scanner exited 1 and preserved the input digest. The focused run scanned two images. The native `startup_helper_pair_smoke.exe` passed ASLR, high-entropy ASLR, DEP, CFG, CET and static CRT. |
| Existing `foundation_pe_hardening_rejects_fixture` | **PASS.** The deliberate rejection matched the fixture's CFG, CET and dynamic CRT assertion. Combined focused CTest exited 8 with only the required helper gate failing. |
| Force external linking with the approved `CGO_ENABLED=0` configuration | **FAIL.** Pinned Go with `-ldflags '-linkmode=external'` required cgo and exited 1 without an output executable. |
| Local complete Windows suite, runtime CET, enrolled helper lifecycle and exact signed package | **NOT_RUN.** Image inspections and the focused fixture tests covered this diagnostic. |

Evidence is under `out/mot-001/`. See `configure.log`, `build.log`, `ctest.log`, `build/mot-001-ctest.xml`, `build/toolchain-identity.json` and `active/` for the scanner report, dumpbin output, external-link diagnostic and Go disassembly.

### Why the build-only change is blocked

The Go image has `DllCharacteristics` `0x8160`, no debug-directory record, and load-config `GuardFlags` `0x800` (security cookie unused). Its Guard CF check and dispatch pointers, function table and table count are all zero. Independent Go disassembly shows `net/http.send` emits an indirect `CALL DX` for `rt.RoundTrip(req)` at pinned Go source `net/http/client.go:266`, with no CFG check or guard dispatch at that call. Go's external linker delegates the already compiled Go object to a host linker. A hardened C wrapper or external linker flags cannot supply the missing Go call-site checks. `/CETCOMPAT` marks compatibility and cannot establish CFG or qualify the Go runtime for CET. [Go external-linking implementation notes](https://go.dev/src/cmd/cgo/doc.go), [Microsoft compiler CFG](https://learn.microsoft.com/en-us/cpp/build/reference/guard-enable-control-flow-guard?view=msvc-170), [Microsoft linker CFG](https://learn.microsoft.com/en-us/cpp/build/reference/guard-enable-guard-checks?view=msvc-170), [Microsoft CET compatibility](https://learn.microsoft.com/en-us/cpp/build/reference/cetcompat?view=msvc-170).

### Next authorized dependency

Keep MOT-001 **BLOCKED** in the steward's progress record. Continue S09 qualification of the bounded native verifier under [ADR-005](../architecture/decisions/ADR-005-release.md#amendment-2026-12-02--bounded-native-tuf-development). That approval covers verifier engineering and qualification. A native helper cutover requires independent parity and durable-state review, supported Windows provisioning and lifecycle evidence, signer and inventory preflight, and exact-package Q01/Q10/Q12 on the candidate. A supported CFG-capable Go toolchain would need separate authorization, pinning and equivalent exact-artifact verification. S06 product acceptance and native cutover remain **BLOCKED**.
