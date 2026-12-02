# S09 · Native bounded TUF differential run

**Run date:** 2026-12-02
**Scope result:** **PASS** for the test-only native differential slice. Native provider qualification and cutover remain **BLOCKED**.

## Baseline and scope

- Recovered the latest committed native verifier checkpoint at `687523db61dabaa8e5a80507757f82497237517c`, after its metadata-graph parent `bc03d582108a6e83d77cb07ace1d5db63926e545`. The approved remote checkpoint before those two local commits is `6c10712a78453d591ce30a6fda096c932b74cdfb`.
- The older prefix report recorded 13 selected matches from 31 Go vectors. At the recovered checkpoint, the committed comparator matched its 25 metadata/payload/root-rotation cases and explicitly skipped the six state-floor cases. This run added the state mirror to the same comparator and checks all 31.
- Source commit: `1c3bbdb54b153e91517a57067fa4d5c978580021` on `codex/s09-native-tuf-extend`.
- Edits are limited to `tests/security/standalone/native_tuf/`. The Go reference verifier and its 31-vector corpus were not changed. No helper, game integration, service, production environment, or shipping build target was edited or used.
- The existing native verifier enforces the approved bounded profile: 512,000-byte root, 16,384-byte timestamp, 2,000,000-byte snapshot, 5,000,000-byte targets/delegation documents, 24 JSON levels, 1,000,000 SAX events, a 32 MiB canonical buffer, and a 128 MiB artifact limit. Corpus and stdin reads remain capped at 16 MiB and are chunked at 64 KiB.

## Changes

- Linked the existing in-memory state mirror into the standalone differential executable. Each vector now follows the Go oracle order: authenticated consecutive root rotation, effective-time check, metadata graph verification, assignment applicability and rollback preflight, payload integrity, then state acceptance. The comparison includes stage, error category, target-request count, verified result, and resulting state.
- Carried all signed target hash algorithms through verification. SHA-256 remains mandatory for the Motchi identity; SHA-512 is checked when present, and unsupported algorithms fail at payload verification like go-tuf v2.6.0. SHA-256 is computed once per payload.
- Added bounded self-checks for canonical key ordering and string escaping, and for matching, mismatching, and unsupported payload hash algorithms.
- Existing vectors exercise strict `spec_version`, globally unique signature key IDs, malformed unauthorized signatures, duplicate JSON members, whitespace/member-order-independent signed-data canonicalization, role thresholds, expiry, root rotation, delegation, applicability, profile rejection, exact payload identity, and rollback decisions.

## Test evidence

| Check | Result | Exact scope |
| --- | --- | --- |
| C++ corpus comparison | **PASS** | 31/31 complete Go oracle results matched, including state JSON. Counts: 6 accepted; 2 metadata binding rejects; 3 expired; 4 invalid; 6 malformed metadata; 3 signature rejects; 1 target reject; 3 payload rejects; 3 preflight rollback rejects. |
| Go-launched native comparator | **PASS** | `TestNativeVerifierParityCorpus` invoked the explicit test-only executable once for each of the 31 newly generated vectors; all subtests passed. The executable received input only, never expected results. |
| Native in-memory state suite | **PASS** | 8 committed Go-oracle cases plus clock regression/equality, expiry, and non-consecutive root rejection checks. This is not durable-state qualification. |
| Go reference/policy packages | **PASS** | `go test -count=1 ./release/policy/... ./tests/security/release/tuf` with pinned Go 1.27.4. |
| Native parser, canonicalization, and hash self-checks | **PASS** | Duplicate member, depth >24, timestamp-size overflow, sorted UTF-8 keys, quote/backslash escaping, SHA-256/SHA-512 match, mismatch, and unsupported algorithm checks. |
| Shipping package hardening, Q10/Q11, live S09 | **NOT_RUN** | This run built and executed only the test comparator and state test. No helper, runtime, service, launch, or network activity occurred. |
| Native provider qualification and cutover | **BLOCKED** | ADR-005 still selects the maintained Go TUF implementation. Steward/consumer review, an ADR policy amendment, independent security review, and broader qualification evidence remain prerequisites. |

The saved ephemeral 31-vector corpus SHA-256 is `d8b8bebc35d2f51e772d626c2d858f4f48074e1f5e686b0a6414f81dfca039d3`. The Go process-mode run regenerates randomized signing keys and compares its own 31 vectors; it does not reuse this file. The native comparator SHA-256 is `e4fce9aedb89fff729ff810c90465502f4d5793374e8d6b46ac4ec745659e378`. The standalone state test SHA-256 is `94655ebb837f5438e77627429048ba40cad71bd426dfdeaee4e30e340ed3f60d`.

Pinned inputs verified for the build: MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4, libsodium 1.0.22 static library SHA-256 `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`, and nlohmann/json 3.12.0 source archive SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`.

## Reproduction

Run from the S09 worktree root with the approved `standalone-s09/out` QA bundle available beside the worktree. The Go generator uses disposable signing keys and writes only the ignored output corpus.

```powershell
$repo = (git rev-parse --show-toplevel).Trim()
$worktrees = Split-Path $repo
$s09Out = Join-Path $worktrees 'standalone-s09/out'
$go = Join-Path $s09Out 's09-helper-tools/go-extract/go/bin/go.exe'
$sodium = Join-Path $s09Out 's09-libsodium-1.0.22/libsodium-1.0.22'
$corpus = Join-Path $repo 'out/s09-native-tuf-31.json'
$source = Join-Path $repo 'tests/security/standalone/native_tuf'
$build = Join-Path $repo 'out/s09-native-tuf-cpp'
New-Item -ItemType Directory -Force (Join-Path $repo 'out') | Out-Null
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = $corpus
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Go oracle generation failed' }
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_CORPUS -ErrorAction SilentlyContinue

$programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
$vs = Join-Path $programFilesX86 'Microsoft Visual Studio/2022/BuildTools'
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$include = Join-Path $sodium 'src/libsodium/include'
$library = Join-Path $sodium 'bin/x64/Release/v143/static/libsodium.lib'
$exe = Join-Path $build 'native_tuf_profile_test.exe'
$command = 'call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $source + '" -B "' + $build + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9 && "' + $cmake + '" --build "' + $build + '" --parallel 2 && "' + $exe + '" "' + $corpus + '"'
& $env:ComSpec /d /s /c $command
if ($LASTEXITCODE -ne 0) { throw 'Native build or 31-vector comparison failed' }

$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = $exe
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Go-launched native differential failed' }
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& $go test -count=1 ./release/policy/... ./tests/security/release/tuf

$stateSource = Join-Path $source 'state'
$stateBuild = Join-Path $repo 'out/s09-native-tuf-state'
$stateExe = Join-Path $stateBuild 'native_tuf_state_test.exe'
$stateCommand = 'call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $stateSource + '" -B "' + $stateBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release && "' + $cmake + '" --build "' + $stateBuild + '" --parallel 2 && "' + $stateExe + '" "' + (Join-Path $stateSource 'oracle_vectors.json') + '"'
& $env:ComSpec /d /s /c $stateCommand
if ($LASTEXITCODE -ne 0) { throw 'Native state suite failed' }
```

The Go test command is run from the repository root. Both native builds use pinned CMake, Ninja, MSVC, and Windows SDK values; the verifier CMake project also verifies the libsodium library digest and downloads only the pinned nlohmann/json source archive.

## Remaining gaps and handoff

- No Go differential vector currently carries both SHA-256 and SHA-512 target hashes. The added native self-check covers the hash implementation, but cross-language multi-hash parity remains **NOT_RUN**; Luna 2 owns additional fixtures. Re-run the corpus when those fixtures are ready without modifying their ownership in this branch.
- The canonicalization differential covers member-order and whitespace variation plus strict parser cases. Unusual extension-number lexemes, broad adversarial fuzzing, and upstream TUF conformance suites are **NOT_RUN**.
- The state implementation remains in-memory. Durable atomic publication, concurrent/cross-process writers, filesystem identity/ACLs, torn writes, clock persistence, and storage rollback are **NOT_RUN**.
- Full Q10/Q11 release handoff, TOCTOU from downloaded bytes through launch, package CFG/CET, Q12, live S09, and any production profile remain outside this run. Only the test comparator and in-memory state test executables ran; no helper, runtime, or downloaded target executable was launched.
- No pinned secret scanner was available in the local environment. The staged source diff passed `git diff --check` and a manual secret-pattern scan with no matches.

Rollback this follow-up with `git revert 1c3bbdb54b153e91517a57067fa4d5c978580021`; this removes the S09 comparison and payload-hash changes without rewriting history or touching the earlier verifier commits. Keep PLAN P5 **NOT_RUN** until the full S09 prerequisites and Q01–Q12 composed acceptance are met. The plan steward should record this test-only evidence without advancing P5 or provider status.
