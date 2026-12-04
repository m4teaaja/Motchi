# MOT-004 native durable-state qualification · 2026-12-04

**Disposition: BLOCKED.** The exact candidate has a native in-memory state model and an incumbent Go durable store. The native adapter remains unimplemented pending the QA storage, enrollment, and persisted-state approvals recorded by S05. This run verified the existing fixtures on `f3b7d537d178905a30c9c33950a92beb6b33b712` from clean worktree `codex/mot-004-native-durable-state`. [S05 specification](../../../handoffs/S05.md#approval-boundary-and-open-decisions) · [S12 review](../../../handoffs/S12.md) · [ADR-005](../../../architecture/decisions/ADR-005-release.md)

## Source findings

| Source | Finding |
| --- | --- |
| [Native state model](../../../../tests/security/standalone/native_tuf/state/README.md) | Takes provider-authenticated input and a caller-supplied time sample. Checks environment/root, consecutive root rotation, role and channel floors, time/expiry, and exact equal-ordinal identities. A rejected operation preserves the supplied state value. The state target has no store or enrollment path. |
| [Go storage](../../../../release/policy/storage.go) · [Windows implementation](../../../../release/policy/storage_windows.go) | Uses a bounded cross-process lock, validates the path and bounded record, distinguishes missing and corrupt reads, and publishes flushed same-directory temporary bytes using write-through replacement. Its legacy schema upgrade is specific to Go. |
| [Go interruption fixture](../../../../release/policy/storage_test.go) | The subprocess writes a **partial** temporary record, syncs that partial record, and exits 42 while holding the lock, before replacement. The parent asserts committed bytes are exact, the temporary record remains inert, the lock becomes available, and a later root rotation persists. This exercises process exit before replacement with a synced partial record. The before-flush, complete-record and after-replacement boundaries, and sudden power loss, are separate qualification cases. |

The first decision is a written approval for one disposable native QA store. The owner needs to name the local directory, trusted ancestors, ACL and filesystem assumptions, and whether QA copies share the store. The owner and S00 need to approve the independent disposable root source and explicit first-enrollment and missing-state recovery procedure. S00 and affected consumers need to approve the native state schema/version, field mapping, error taxonomy, and compatibility boundary. This assignment refers no import, migration, reset, or provider handoff for approval. Go remains active. A privileged restoration of older valid state requires a separately approved trusted anchor to make a rollback-resistance claim. [S05 implementation backlog](../../../handoffs/S05.md#bounded-implementation-backlog-and-exit-criteria)

## Candidate checks

Windows 11 x64 build 26100 used fixed local NTFS. Tool identities matched Go 1.27.4, MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, and the pinned nlohmann/json 3.12.0 archive. Git tree IDs at the tested commit are `b59a4a3abedcc30f9173ae336d21ddb0216710ab` for the native-state target and `0334a8f0dcb6670f9e0906a216f653efc393d879` for Go `release/policy`.

| Check | Result |
| --- | --- |
| Go reference state and release-security tests | **PASS**, 19 top-level tests across both Windows packages, including the subprocess interruption, floor monotonicity under contention, rejected-byte preservation, expiry/cancellation before commit, corrupt persisted invariants, hard link and nonregular paths, and junction/unprotected-directory rejection. |
| Go vet | **PASS**, both named packages. |
| Native in-memory state | **PASS**, fresh Release build and all eight checked-in Go-derived cases, including accepted state, sequential rotation, replay, and unchanged rejection state. The executable also ran its compiled time-boundary checks. |
| Native PE hardening | **PASS**, one image with ASLR, high-entropy ASLR, DEP, CFG instrumentation, CET and static CRT. The first verification invocation was **BLOCKED** by the child Windows PowerShell execution policy. The retry ran the same checked-in scanner in the active PowerShell with pinned MSVC on `PATH`. The executable hash matched before and after the scan. |
| Durable native adapter and provider cutover | **BLOCKED**, pending the approvals above and the independent provider prerequisites. |
| Native DS-01–DS-16, composed P5, exact-package Q01/Q10/Q12, live standalone, game and release acceptance | **NOT_RUN**. No qualifying executable test for these claims ran. |

No assertion failed in the executed suites. Evidence files are local under `out/mot004-native-durable-state` in the assigned worktree. Go test temp directories were disposable, and no service, game, or product executable was launched.

| Evidence | SHA-256 |
| --- | --- |
| `state/native_tuf_state_test.exe` | `8ba65f95ca91f82a5404958d1df19ff01b702c1d35460c8281622038570f187f` |
| Checked-in `oracle_vectors.json` | `2fec90271897f22dfe624f9cb74df0bf4722221952c5a46f8abfd255ea737ee8` |
| Downloaded `json.tar.xz` | `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa` |
| `go-reference-tests.log` | `ed50eb314a790d137e648242c0f7ff0dab18372778fe74c384bc5455b9096696` |
| `native-build.log` | `fa39c14b4b043c26e25101f0900b1da905d4c358a48ee5fa339bd48d4c6c8ff5` |
| `native-pe-first-attempt.log` | `db2a20c7e6da9e918bcddecdd672bf59ca2dcf66143fa8b41bf94f90436f88ba` |
| `native-pe.log` | `545bfca94ca3022a4ed6affdbe689bf06cb4d594cb9d7f5d47b0acdb5a171cd6` |
| `native-state-tests.log` | `db99da8dad8fd00b1796633378da4feffa3e94c8927593c49a3aee4bcb2ed4f4` |

### Reproduction

From the exact candidate worktree, use the locked Go executable and Visual Studio Build Tools. Use a fresh build directory under the worktree for a new run.

```powershell
$root = (git rev-parse --show-toplevel).Trim()
$go = Join-Path (Split-Path $root) 'standalone-s09/out/s09-helper-tools/go-extract/go/bin/go.exe'
$vs = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/2022/BuildTools'
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$src = Join-Path $root 'tests/security/standalone/native_tuf/state'
$out = Join-Path $root 'out/mot004-native-durable-state'
$build = Join-Path $out 'state'
New-Item -ItemType Directory -Force -Path $out | Out-Null
$env:GOTOOLCHAIN = 'local'
$env:GOFLAGS = '-mod=readonly'
$env:GOWORK = 'off'
& $go test -count=1 -timeout=90s -v ./release/policy ./tests/security/release 2>&1 |
    Tee-Object -FilePath (Join-Path $out 'go-reference-tests.log')
& $go vet ./release/policy ./tests/security/release
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' +
    $cmake + '" -S "' + $src + '" -B "' + $build + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' +
    $ninja + '" -DCMAKE_BUILD_TYPE=Release && "' + $cmake + '" --build "' + $build + '" --parallel 2') 2>&1 |
    Tee-Object -FilePath (Join-Path $out 'native-build.log')
$exe = Join-Path $build 'native_tuf_state_test.exe'
$builtHash = (Get-FileHash -LiteralPath $exe).Hash
$lockedMsvcBin = Join-Path $vs 'VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64'
$env:PATH = "$lockedMsvcBin;$env:PATH"
& (Join-Path $root 'build/ci/foundation/check-pe-hardening.ps1') -Directory $build 2>&1 |
    Tee-Object -FilePath (Join-Path $out 'native-pe.log')
if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath $exe).Hash -cne $builtHash) {
    throw 'Native test image did not verify'
}
& $exe (Join-Path $src 'oracle_vectors.json') 2>&1 |
    Tee-Object -FilePath (Join-Path $out 'native-state-tests.log')
```
