# MOT-004 native verifier boundary measurements

**Status: BLOCKED / NOT_RUN. No PASS claim for MOT-004.** This is an
environment and evidence record, not qualification evidence. The proposal is
provisional only; no work limit or time cap is enforced.

## Scope and host

Requested target: 32 authorized keys per role, 352 signature checks, 1 MiB
total canonical bytes, 2 root rotations, 16 MiB signed bytes, 1,000 ms wall,
and 750 ms CPU. The allowed native test target is `verifyBounded`; the Go
oracle is the release TUF implementation. This workstation is **NOT the
declared minimum host**, so even completed measurements here would not qualify
the minimum-host requirement.

Windows reports version 10.0.26100.0, Windows 10 Enterprise LTSC 2024
Evaluation, 24H2, build 26100.9974. CPU model: NOT_RUN (system inventory query
was denied). Verifier source commit: `6f942dc296b8e62b67af29ab432ba3f13b483a7c`
(worktree HEAD ref read from metadata; Git status/diff could not be executed).
Toolchain:
NOT_RUN; pinned vcvars64/MSVC, CMake, and Ninja were not discoverable. Go:
1.27.4. libsodium input: `out/sodium/x64/Release/v143/static/libsodium.lib`,
SHA-256 `62815491F5EF88E83A14194358D8E9A6CD01B7F43B646FCB59A647BD12C88621`.

## Results

No native binary was built or executed. No request was run through the Go
oracle for this boundary matrix. All rows are NOT_RUN; result, stage, error,
wall, CPU, peak working set, and work counters are unavailable. Consequently
there are no parity mismatches observed; parity is unassessed, not confirmed.

| Dimension | limit-1 | limit | limit+1 | Combined exact limits |
| --- | --- | --- | --- | --- |
| Authorized keys per role | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Signature checks | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Total canonical bytes | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Root rotations | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Signed bytes checked | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Wall-time boundary | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| CPU-time boundary | NOT_RUN | NOT_RUN | NOT_RUN | NOT_RUN |
| Late-threshold success | NOT_RUN | — | — | — |
| Old-root threshold failure | NOT_RUN | — | — | — |
| New-root threshold failure | NOT_RUN | — | — | — |
| Noncanonical-key rejection | NOT_RUN | — | — | — |

Per-case 20 cold-process samples and median/p95/max: NOT_RUN. Peak working set:
NOT_RUN. Exact native counts: NOT_RUN. Go-oracle work counts are not exposed by
the existing oracle API and are NOT_OBSERVABLE without changing that API.

## Reserve and disposition

Reserve against 750 ms CPU: **unknown / NOT MEASURED**. Reserve against
1,000 ms wall: **unknown / NOT MEASURED**. No safety margin can be claimed.
MOT-004 remains BLOCKED pending the complete per-case, per-process, 20-sample
matrix on the declared minimum host and independent review. The requested
case matrix and measurement protocol are in
`tests/security/standalone/native_tuf/measure/README.md`.

## Commands and blockers

Executed environment probes:

```powershell
Get-Content .git
git status --short --branch
git rev-parse HEAD
Get-Command git.exe,go.exe,cmake.exe,cl.exe,ninja.exe -ErrorAction SilentlyContinue
Get-ChildItem 'C:\Program Files' -Recurse -Filter vcvars64.bat -ErrorAction SilentlyContinue
Get-CimInstance Win32_Processor
Get-FileHash out/sodium/x64/Release/v143/static/libsodium.lib -Algorithm SHA256
```

The environment returned access denied for Git execution and processor
inventory; Go was available, but CMake, Ninja, MSVC, and `vcvars64.bat` were
not found. The
supplied JSON and libsodium directories are present. Build and measurement
commands were therefore NOT_RUN; substituting another compiler, host, or
unverified binary would not establish the requested evidence.

The existing Go oracle package compiled and its test command exited zero:

```powershell
$env:GOTOOLCHAIN='local'; $env:GOPROXY='off'; go test ./tests/security/standalone/native_tuf/oracle
```

Result: `ok ... 0.505s`. Native aggregate tests skip their native comparisons
when `MOTCHI_NATIVE_TUF_AGGREGATE_EXE` is unset, so this is not parity evidence
or a qualification measurement.
