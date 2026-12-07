# Native user-DPAPI credential storage QA

Assignment: one isolated S06/PRV-01 test-only parity building block, baseline
`e3bb6a12d0476425fdfd0f7ba473c046af41867f`, branch
`codex/native-credential-store-qa`. This handoff belongs to the commit containing
it. No push, merge, production publication or PLAN gate advancement.

## Changes and boundaries

- `client/provisioner/native-qa/credential_store.hpp` and `.cpp`: C++20 store and
  noncopyable erased secret buffers, with no default path. The caller injects an
  existing disposable test-output directory and a bounded leaf; all state lives
  in its protected `credential-store-qa-<leaf>` child. No LocalAppData lookup.
- `credential_store_test.cpp`: fresh random disposable roots, independent
  Windows DPAPI oracle, Ed25519 signature checks, malformed/corrupt/wrong-purpose
  cases, concurrent independent stores, private ACL and path/file-identity cases,
  deterministic failures after temp creation/write/flush, blocked rename and retry.
- `native-qa/CMakeLists.txt`: separate `native_credential_store_test` executable
  and 30-second CTest, linked only to existing pinned libsodium, Windows crypt32,
  advapi32 and the existing hardening interface. Never linked into the helper.
- `tests/integration/provisioner/native-qa-smoke.ps1`: include all QA images in a
  pre-execution PE scan and bind the credential CTest to its exact image hash.
  When a local nlohmann archive is supplied, pass it to the legacy-junction probe
  too, and label that mode accurately. That prevents this probe fetching a public
  archive. Existing default-download failure/timeout fixtures remain loopback-only.

DPAPI uses exactly `CRYPTPROTECT_UI_FORBIDDEN`; no machine scope or UI is requested.
The Go purpose-separated entropy and filenames are preserved. Private-key bytes
are the 64-byte Ed25519 seed/public-key representation, checked by derivation;
sessions are exactly 32 bytes. Envelope reads stop at 16 KiB, decrypted values at
4 KiB, signing inputs at 4 KiB. Invalid loads erase the caller's previous result.
Missing/corrupt/wrong-purpose state never triggers implicit replacement. Device
creation and initial session storage use non-replacing commits. Session rotation
requires a constant-time predecessor match; clear is idempotent and can remove a
corrupt regular single-link session without touching the device key.

The store validates current-user ownership and a DACL limited to that user and
SYSTEM, rejects reparse points, directories as credentials and multiple links,
and holds non-delete-sharing directory handles. A nonwaiting exclusive lock-file
handle serializes cooperating store objects/processes. It returns unavailable
when contended. Each write creates one random exclusive ciphertext temp, flushes
it and atomically renames through that same open handle. Failure cleanup marks
only that handle for deletion; it never deletes a guessed path or scans a glob.
No recovery sweep of crash-orphaned temps is implemented.

No shared contract/schema, dependency/toolchain lock, shipping target, startup
selection, provider, policy, account or real credential changed. The new target
has no networking APIs or network imports. Only pre-existing smoke fixtures use
HTTP, bound to `127.0.0.1`; no public endpoint is requested with both local archive
arguments. No game, reference repository, real Motchi user state or system policy
was touched.

## Provenance

New independently authored C++ implementation and synthetic tests, using the
product-owned Go implementation/tests as behavioral reference at the baseline:

| Source | SHA-256 |
| --- | --- |
| `client/provisioner/credential_store_windows.go` | `341a6f212c2dae5bf5fc3c485fc59f385afe6976a34be21d4662b96d804407fc` |
| `client/provisioner/credential_store_windows_test.go` | `8c0eb60a9e75d55a811d0207bcc895a15a3f478e30f370ebfba4d3e10f04c0b7` |

No A/B code or third-party source was copied. Existing libsodium 1.0.22 ISC and
dependency notices remain in effect. Archive/static-library digests are unchanged
in `native-qa/dependency-lock.json`; CMake verifies and extracts local pinned bytes.

## Validation

Profile: Windows 11 Enterprise LTSC Evaluation x64 build 26100, pinned MSVC
19.44.35230.0/toolset 14.44.35207, SDK 10.0.26100.0, CMake 3.31.6-msvc6,
Ninja 1.12.1, PowerShell 7.7.0. Compiler/linker/CMake/Ninja hashes were checked
against `build/toolchains/toolchain-lock.json` before builds. No tool was installed.

From an x64 developer environment initialized with
`vcvars64.bat 10.0.26100.0 -vcvars_ver=14.44`, the focused local runner
`pwsh -NoProfile -File out/credential-build.ps1` configures Release with the
verified CMake/Ninja/compiler/linker and both pinned local archives, then runs:

```powershell
& $cmake --build out/credential-focused --target native_credential_store_test
powershell.exe -NoProfile -ExecutionPolicy Bypass -File build/ci/foundation/check-pe-hardening.ps1 -Directory out/credential-focused
& $ctest --test-dir out/credential-focused -R '^native_credential_store_test$' --output-on-failure -V
```

Focused result **PASS**: 1/1 CTest, all named assertion groups, PE 1 image / 0
failures (ASLR, HEASLR, DEP, CFG, CET marker, static CRT). Imports are only
ADVAPI32.dll, CRYPT32.dll and KERNEL32.dll. Final evidence:
`out/credential-focused-final.log`; test image SHA-256
`296b46019d3df72a4a14774e851e530637c1d7b83070aa0d34a0c7ca317a2034`.

Full smoke invocation (both variables denote pre-existing verified local archive
files; archive source paths and exact tool hashes are recorded in smoke evidence):

```powershell
pwsh -NoProfile -File tests/integration/provisioner/native-qa-smoke.ps1 -SodiumArchiveSource $SodiumArchiveSource -NlohmannArchiveSource $NlohmannArchiveSource
```

Final full smoke **PASS**: all 9/9 CTests; 14 base pipe/process fixtures plus 11
malformed-context cases (25 total); helper
verifier/lifecycle self-tests; native pairing; standalone startup error 602 and
Exit. PE scan: 9 QA images / 0 failures before CTest, then exactly 3 composed
images / 0 failures with hashes unchanged by scanning. CFG runtime enforcement
rejected the invalid synthetic target (`0xc0000409`). CET hardware enforcement
is **BLOCKED** on this host (`CPU_CET_SS=0`, process shadow stack disabled);
the PE CET compatibility marker passes and does not establish hardware enforcement.
Evidence: `out/credential-native-smoke-final.log` and
`out/native-qa-77d8fbe6d1434aecbfa932a6a330bb9a/smoke-evidence.txt`.

| Final smoke image | SHA-256 |
| --- | --- |
| `native-helper/native_credential_store_test.exe` | `d6b327bd87b678186e8bf98a7af15ba4eb1f22cf78d0a86b7ca09515432998a1` |
| `motchi_provisioner.exe` | `b58d908089195c9a3619cd79c47ea6e2d2433eaf65bb87b3f3f1231fc5b9ec6b` |
| `startup_helper_pair_smoke.exe` | `ab8e8ab43720b4a593ca3a0eae4823a1b8f9c9fea5dd4b1d66500ad3a6cbfa1a` |
| `motchi_standalone_startup.exe` | `5680ea8cc52f99484df4bc11e5e407b5004052276401e657b24d1cd552384837` |

The focused and full-smoke executables were built in different directories;
their distinct hashes identify their own runs, not a reproducibility claim.

Initial focused failures are retained in `out/credential-focused-initial.log`,
`-second.log` and `-third.log`. Corrected: normalize CMake's forward-slash path
before extended Win32 use; avoid an invalid empty-input DPAPI oracle call; open
directory pins with GENERIC_READ, since FILE_READ_ATTRIBUTES alone did not block
directory rename. The last defect was exposed by the real rename regression and
the corrected test passes. A final scope review also added exception-safe DPAPI
output erasure, followed by a final focused rebuild and full smoke rerun.

## Remaining work, review and rollback

This is fixture-level storage evidence, not enrollment, Discord/OAuth, online
authorization, authentication, provider cutover, shipping storage approval or a
full Q07/Q10/Q11 acceptance. Cross-user DPAPI isolation and power-loss/crash
durability are **NOT_RUN**; explicit flush/failure tests do not establish them.
Same-user/admin hostile code containment remains outside the threat model.
Process-crash orphan reclamation is not implemented. Independent review, hosted
CI, pinned Gitleaks and integration checks are pending the parent candidate; the
parent owns that scan/integration. No Go check was required for this native-only
package. No secrets or real credentials appear in source, argv or diagnostics.

Proposed steward progress: record this narrow native QA storage building block
as tested, with no P2/P5 or release gate advancement. PLAN remains untouched.
Next: independent review of these exact sources, then candidate integration and
candidate checks. Rollback: revert this one isolated commit; retain ignored local
evidence. No server, schema or real credential migration is needed.
