# Native TUF timestamp compatibility and performance evidence

**Date:** 2026-12-02 (Europe/Berlin)

**Branch:** `codex/s09-native-tuf-compatibility`

**Baseline:** `cf4a1be8981db4e8e7ef7da4241db8624d6432cf`

**Scope:** standalone test-only C++ verifier, synthetic Go differential fixtures, and their test evidence. No Go release verifier, release policy, contract, helper, service, runtime, shipping graph, or production setting changed.

## Compatibility correction

The S12 independent qualification reproduced a signed TUF timestamp accepted by the Go reference and rejected by the standalone C++ test comparator: Go timestamp parsing accepts fractional seconds longer than nanosecond precision and truncates excess digits. The native parser previously rejected every fraction longer than nine digits.

The native parser now consumes the full fractional digit sequence, accumulates only its first nine digits, and retains the existing nanosecond normalization. Empty fractions and malformed trailing syntax still fail. Existing metadata byte and SAX-event bounds continue to bound input size; no new profile or release-policy limit was added.

The permanent vector `timestamp-expiry-fraction-over-nanosecond-precision` changes the expiry spelling to `2026-11-29T13:00:00.000000000123456789Z` while preserving the original genuine signature. The Go oracle parses it to the same signed timestamp value. Existing coverage remains intact: 60 prior differential vectors plus this case (61 total), and all eight state fixtures.

## Environment and artifact identity

- Windows 11 Enterprise LTSC Evaluation, x64, build 26100; Intel Core i9-10850K, 10 cores / 20 logical processors.
- MSVC 19.44.35230.0, toolset 14.44.35207; Windows SDK 10.0.26100.0; CMake 3.31.6-msvc6; Ninja 1.12.1; Go 1.27.4; libsodium 1.0.22.
- SHA-256: `cl.exe` `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226`; `link.exe` `49a5df25c3182a22684375b1d62a025016deffccea247894fe5ca2c85610c6a6`; CMake `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec`; Ninja `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8`; Go `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`; libsodium static library `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`.
- The test-only nlohmann/json 3.12.0 source archive remains pinned by CMake SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`.
- Fresh Release comparator `out/s09-native-tuf-compatibility/native/native_tuf_profile_test.exe`: SHA-256 `2db7c9f41ace9085c2b70f2cf6a548f9ee2deaa5f37fb4322699028656755e1e`.
- Fresh Release state executable `out/s09-native-tuf-compatibility/state/native_tuf_state_test.exe`: SHA-256 `d5aa6277e87453c2e76ac19e3276dd6270105fd1b5c6dddad31a131492606c03`.
- Generated 61-vector oracle corpus: SHA-256 `9c544752bdd2467b34bfe9faafd31aa4de9666450afc910cf9d56fccac724f2e`. The unchanged eight-vector state corpus: SHA-256 `2fec90271897f22dfe624f9cb74df0bf4722221952c5a46f8abfd255ea737ee8`.

All executables and generated corpus bytes are ignored local test outputs. The executable identities above are the exact binaries used by the comparison and timing runs.

## Reproduction and compatibility results

From the clean assigned worktree root, resolve the pinned tools and run with `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`. The source archive hashes for libsodium and nlohmann/json are checked by the existing build configuration.

```powershell
$root = (git rev-parse --show-toplevel).Trim()
$out = Join-Path $root 'out/s09-native-tuf-compatibility'
$tools = Join-Path (Split-Path $root) 'standalone-s09/out'
$go = Join-Path $tools 's09-helper-tools/go-extract/go/bin/go.exe'
$sodium = Join-Path $tools 's09-libsodium-1.0.22/libsodium-1.0.22'
$include = Join-Path $sodium 'src/libsodium/include'
$library = Join-Path $sodium 'bin/x64/Release/v143/static/libsodium.lib'
$vs = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/2022/BuildTools'
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$env:GOTOOLCHAIN = 'local'; $env:GOFLAGS = '-mod=readonly'; $env:GOWORK = 'off'
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = Join-Path $out 'oracle.json'
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf

$src = Join-Path $root 'tests/security/standalone/native_tuf'
$nativeBuild = Join-Path $out 'native'; $stateBuild = Join-Path $out 'state'
$sodiumHash = '44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9'
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $src + '" -B "' + $nativeBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=' + $sodiumHash + ' && "' + $cmake + '" --build "' + $nativeBuild + '" --parallel 2 && "' + (Join-Path $nativeBuild 'native_tuf_profile_test.exe') + '" "' + (Join-Path $out 'oracle.json') + '"')
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + (Join-Path $src 'state') + '" -B "' + $stateBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release && "' + $cmake + '" --build "' + $stateBuild + '" --parallel 2 && "' + (Join-Path $stateBuild 'native_tuf_state_test.exe') + '" "' + (Join-Path $src 'state/oracle_vectors.json') + '"')

$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = Join-Path $nativeBuild 'native_tuf_profile_test.exe'
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_CORPUS -ErrorAction SilentlyContinue
& $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& $go test -mod=readonly -count=1 ./release/policy/... ./tests/security/release/tuf
& $go vet -mod=readonly ./release/policy/... ./tests/security/release/tuf
```

Results on these exact executables and fixtures:

- Go oracle generation: **PASS**, 61/61 named vectors.
- Native file mode: **PASS**, 61/61 complete stage/error/request/verified-result/state comparisons; 15 accepted results and six payload failures matched.
- Go-launched native stdin mode: **PASS**, all 61 vectors matched complete expected results and state.
- Native state suite: **PASS**, all eight unchanged fixtures.
- Scoped Go tests and vet: **PASS** for `./release/policy/...` and `./tests/security/release/tuf`.
- Pinned secret scan, gofmt, and `git diff --check`: **PASS** after the final documentation was added (commands recorded in the handoff).

## Timing method and results

Warm elapsed wall-clock measurements include one process launch per sample. No tracing, debugger, instrumentation, network access, signing service, or live artifact was used. Samples were collected sequentially on the environment above after the build and initial correctness runs. The median is the middle sorted sample; p95 uses nearest-rank selection. Commands redirected program output to `$null` so terminal rendering was excluded.

| Workload | Samples | Min | Median | p95 | Max |
| --- | ---: | ---: | ---: | ---: | ---: |
| `go test -count=1 -run '^TestNativeVerifierParityCorpus$' ./tests/security/release/tuf` with `MOTCHI_NATIVE_VERIFIER_TEST_EXE` set; Go fixture/signing/oracle work plus 61 native stdin child comparisons | 7 | 1,774.708 ms | 1,796.782 ms | 1,805.922 ms | 1,805.922 ms |
| Native comparator file mode on the generated 61-vector JSON corpus | 25 | 172.225 ms | 173.756 ms | 179.987 ms | 180.177 ms |
| Native in-memory state executable on the unchanged eight-fixture corpus | 25 | 7.800 ms | 8.032 ms | 9.825 ms | 15.476 ms |

Reproduce the timing samples after building and setting the same paths/environment:

```powershell
$parityTimes = @(); for ($i=0; $i -lt 7; $i++) {
  $sw=[Diagnostics.Stopwatch]::StartNew()
  & $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' ./tests/security/release/tuf *> $null
  $sw.Stop(); if ($LASTEXITCODE -ne 0) { throw 'Timed stdin run failed' }
  $parityTimes += $sw.Elapsed.TotalMilliseconds
}
$fileTimes = @(); for ($i=0; $i -lt 25; $i++) {
  $sw=[Diagnostics.Stopwatch]::StartNew(); & $exe $corpus *> $null; $sw.Stop()
  if ($LASTEXITCODE -ne 0) { throw 'Timed file comparator run failed' }
  $fileTimes += $sw.Elapsed.TotalMilliseconds
}
$stateTimes = @(); for ($i=0; $i -lt 25; $i++) {
  $sw=[Diagnostics.Stopwatch]::StartNew(); & $stateExe $stateVectors *> $null; $sw.Stop()
  if ($LASTEXITCODE -ne 0) { throw 'Timed state suite run failed' }
  $stateTimes += $sw.Elapsed.TotalMilliseconds
}
```

These are reproducible workload timings, not a per-signature or per-vector microbenchmark. File and state values include process startup. The stdin figure also includes Go package/test startup, synthetic key generation/signing, reference verification, state fixture work, and process startup for all native comparisons. The small fixed fixture corpus does not measure large authorized-key graphs or establish a production latency budget. No throughput extrapolation or aggregate cryptographic work bound is claimed; S12's many-authorized-key workload qualification remains open. Network, service, launch, durable state, game and release-candidate performance are outside this run.

## Gate disposition

The reported interoperability discrepancy is **RESOLVED for the named lexical case** and the expanded 61-vector fixture set is **PASS**. The unchanged native state fixture suite is **PASS**. This evidence does not widen security acceptance or qualify a native provider. Native provider qualification/cutover remains **BLOCKED**; P5 remains **NOT_RUN**. Durable state, the aggregate authorized-signature workload, exact shipping artifact Q12, signed inventory authority, live standalone execution, game validation and production distribution remain outside scope and at their existing gates.
