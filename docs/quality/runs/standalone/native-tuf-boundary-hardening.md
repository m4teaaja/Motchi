# S09 native TUF boundary hardening

**Date:** 2026-12-02
**Branch baseline:** `2780d3029439325b8218fe55c5d15808682e6112` (`codex/s09-native-tuf-regression-corpus`)
**Native source checkpoint:** `d4c8a748b275d0f559522c23bd29d732b8224328`
**Strict Ed25519 comparison checkpoint:** `dde44fec06b4807e04734082b3690ae5eca58e4b`
**Scope:** standalone test-only native verifier and differential hardening. Go verification implementation, release policy, ADR-005, helper, service, runtime, deployment and live infrastructure were not changed.

## Review findings and resolutions

- **Unsigned integer conversion:** nlohmann/json's integer predicate also matches unsigned values. Native typed integer extraction now checks unsigned values first and range-checks before converting to `int64_t`. Canonicalization rejects unsigned values above the signed range before any signed conversion. Unknown Go extension values normalize unsigned values to `double` before checking signed integer values, matching the Go typed round trip.
- **Timestamp conversion:** metadata and state parsers validate every numeric component and calendar date. Expiry comparisons use checked `(Unix seconds, nanoseconds)` pairs across Go's supported 0000–9999 year range instead of converting the entire instant to signed Unix nanoseconds. The state clock adapter separately performs checked conversion and recognizes both exact `int64` Unix-nanosecond endpoints. Invalid/out-of-domain clock samples fail closed. Fractional nanoseconds, comma/dot fractions, timezone offsets and expiry equality are retained.
- **Signature workload:** signature envelope IDs are indexed once after duplicate-ID and syntax validation. Role verification performs indexed lookup instead of rescanning every signature for every authorized key. Work remains bounded by existing metadata byte, SAX event, depth and canonical-byte profile limits; no new role/signature count limit or release-policy decision was introduced. A 64-entry unauthorized-signature regression vector exercises the workload path.
- **S12 envelope findings:** retained duplicate authorized/unauthorized IDs, malformed unauthorized signature and unsupported spec-version rejection coverage. The complete verifier now agrees with the Go oracle on all supplied cases. This closes the earlier native-prefix findings without changing the historical S12 record.
- **Differential gaps:** added maximum-safe and over-limit role versions, unsigned overflow, typed and extension canonicalization boundaries, Go year-9999 expiry, malformed numeric time, incorrect target SHA-512 despite correct SHA-256, cross-channel accepted-role rollback, and rejection-state equality. The corpus now has 60 cases, up from 51 in the assigned baseline and 31 before that expansion.
- **File comparator:** removed the 31-case assumption. File mode rejects malformed or empty corpora and compares every element; expected stage, error, request count, verified result and state comparisons remain strict.

## Corpus inventory

The 60 named Go oracle vectors comprise the baseline 51 plus nine additions: `timestamp-expiry-negative-hour-component`, `timestamp-version-uint64-overflow`, `maximum-safe-role-version-and-ordinal`, `role-version-above-maximum-safe-integer`, `timestamp-extension-uint64-boundary`, `timestamp-expiry-go-year-9999`, `signature-envelope-bounded-unauthorized-work`, `target-sha256-correct-sha512-metadata-wrong`, and `cross-channel-accepted-role-rollback-floor`.

The unchanged eight-vector native state fixture suite also runs. State rejections compare the complete input/output JSON; the Go oracle asserts rejected operations preserve the exact state file bytes. The differential comparator compares complete expected state for every vector.

## Toolchain and artifacts

Pinned Windows x64 inputs: Go 1.27.4; MSVC 19.44.35230.0/toolset 14.44.35207; Windows SDK 10.0.26100.0; CMake 3.31.6-msvc6; Ninja 1.12.1; libsodium 1.0.22 with the locked static-library SHA-256; nlohmann/json 3.12.0 with the locked source-archive SHA-256. A fresh Release comparator and state executable were built from this worktree; no prior executable was used.

Exact tool identities matched `build/toolchains/toolchain-lock.json`: `cl.exe` SHA-256 `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226`; linker SHA-256 `49a5df25c3182a22684375b1d62a025016deffccea247894fe5ca2c85610c6a6`; CMake SHA-256 `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec`; Ninja SHA-256 `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8`; Go executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`; libsodium static library SHA-256 `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`. The pinned nlohmann/json 3.12.0 source archive SHA-256 is `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`.

Native source tree SHA-1 object identity: `76fcf7e791fb108ee2b1db8c2584ebf0115f4fe6`. Fresh Release comparator SHA-256: `1fb54e9aea06812d7dba8a1106a5ab36645fa12215144120065321bb7782888c`. Fresh native state executable SHA-256: `791674d9f42b74e952f8a2007aeeeca2b104b3b3c4e51f5ac0db8a53e2a8b233a`. The 60-vector oracle corpus SHA-256: `35f9b03971392f02d49641a58e93d3f25a7e2b3509f6f7d048e098ef61b164f6`. Pinned gitleaks 8.30.1 executable SHA-256: `17157e2ee8b76fc8b1d8bee607a250e34b8a8023c8bc81822d4b5ee4d78fcb7c` (archive SHA-256 is locked as `d29144deff3a68aa93ced33dddf84b7fdc26070add4aa0f4513094c8332afc4e`). Gitleaks found no issues in all 10 staged source and documentation files.

## Commands and results

Run from the repository root in the pinned Windows lane. The variables below resolve the locked sibling Go/libsodium artifacts and pinned Visual Studio tools without writing machine-local absolute paths into this report. All build and corpus outputs are ignored under `$root/out`.

```powershell
$root = (git rev-parse --show-toplevel).Trim()
$tools = Join-Path (Split-Path $root) 'standalone-s09/out'
$go = Join-Path $tools 's09-helper-tools/go-extract/go/bin/go.exe'
$sodium = Join-Path $tools 's09-libsodium-1.0.22/libsodium-1.0.22'
$include = Join-Path $sodium 'src/libsodium/include'
$library = Join-Path $sodium 'bin/x64/Release/v143/static/libsodium.lib'
$vs = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/2022/BuildTools'
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = $null
& $go fmt ./tests/security/release/tuf
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = Join-Path $root 'out/s09-native-tuf-hardening.json'
& $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf

$nativeSource = Join-Path $root 'tests/security/standalone/native_tuf'
$nativeBuild = Join-Path $root 'out/s09-native-tuf-hardening-native'
$stateBuild = Join-Path $root 'out/s09-native-tuf-hardening-state'
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $nativeSource + '" -B "' + $nativeBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9 && "' + $cmake + '" --build "' + $nativeBuild + '" --parallel 2 && "' + (Join-Path $nativeBuild 'native_tuf_profile_test.exe') + '" "' + (Join-Path $root 'out/s09-native-tuf-hardening.json') + '"')
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + (Join-Path $nativeSource 'state') + '" -B "' + $stateBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release && "' + $cmake + '" --build "' + $stateBuild + '" --parallel 2 && "' + (Join-Path $stateBuild 'native_tuf_state_test.exe') + '" "' + (Join-Path $nativeSource 'state/oracle_vectors.json') + '"')
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = Join-Path $nativeBuild 'native_tuf_profile_test.exe'
& $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = $null
& $go test -mod=readonly -count=1 ./release/policy/... ./tests/security/release/tuf
& $go vet -mod=readonly ./release/policy/... ./tests/security/release/tuf
git diff --check
git diff --cached --check
$scannerDir = & (Join-Path $root 'build/ci/foundation/install-tool.ps1') -Tool gitleaks -Destination (Join-Path $root 'out/s09-pinned-secret-scan')
$scanner = Join-Path $scannerDir 'gitleaks.exe'
foreach ($path in (git diff --cached --name-only)) { & $scanner dir --no-banner --redact $path; if ($LASTEXITCODE -ne 0) { throw "Pinned gitleaks failed on $path" } }
```

**Results:** Go oracle 60/60 PASS; native file comparison 60/60 PASS; Go-launched native stdin comparison 60/60 PASS; native state suite 8/8 PASS; scoped Go tests PASS; scoped Go vet PASS; diff whitespace check PASS. There were no oracle discrepancies. P5 remains **NOT_RUN**. Native provider qualification/cutover remains **BLOCKED**.

During test development, the first unsigned-extension fixture attempted to create a Go signature over a `uint64` value already normalized to an unsupported floating-point value; that failed in fixture authoring before reaching verification. Replacing it with an unsigned raw metadata mutation produced the intended Go oracle `metadata/metadata` rejection and passed native parity. The state parser's new negative-hour assertion initially exposed acceptance of `-1` as an hour; that check was corrected, then the rebuilt state and differential suites passed. These were resolved test-development findings, not remaining discrepancies.

## Strict Ed25519 divergence and integration gates

The comparison branch adds strict Go Ed25519 admission (pinned `filippo.io/edwards25519`), authoring checks and a proposed ADR-005 policy amendment. This assignment deliberately remains based on the 51-vector regression branch and does not import those changes. The active Go verifier and policy remain unchanged here. Native signature checks use libsodium's strict primitive admission, but this differential assignment does not qualify exact whole-graph strict-policy parity or authorize provider substitution.

Before integrating the strict branch, S00 must steward the policy/contract amendment after S05, S11 and S12 consumer review and updated golden fixtures. Independently preflight the exact enrolled incumbent root and all authorized root/delegated keys against the strict rules, then confirm enough eligible signatures exist for every required consecutive transition. If the incumbent cannot enter the strict updater, retain current trusted state and stop; do not reset state, lower floors, skip root versions or introduce a fallback. Authorized root, role, signer and inventory evidence remains a separate blocked preflight.

## Disposition and next review

No remaining mismatch was observed. This run does not qualify fuzzing, upstream TUF conformance, durable/cross-process state, package Q12, Q10/Q11, P5 composed acceptance, a native provider, or any production profile. Keep ADR-005 and the active Go release policy unchanged. Recommended independent Sol scope: inspect unsigned dispatch and numeric canonicalization at both signed/unsigned boundaries; verify year 0000–9999 and exact Unix-nanosecond endpoints plus malformed components; audit state preservation across all rejection stages; review indexed signature workload and existing bounds; rerun all 60 file/stdin comparisons; then compare integration against the strict Ed25519 requirements and confirm P5/provider classifications.
