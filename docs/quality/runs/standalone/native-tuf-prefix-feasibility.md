# S09 native TUF prefix feasibility

**Disposition:** test-only feasibility prototype. No provider cutover or policy activation.

## Scope

This prototype implements only the authenticated metadata prefix from an enrolled root through timestamp to snapshot. It uses C++20 with the already selected libsodium 1.0.22 Ed25519/SHA-256 primitives and nlohmann/json 3.12.0 for parsing. The JSON source archive is pinned by SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`, matching the [upstream v3.12.0 release record](https://github.com/nlohmann/json/releases/tag/v3.12.0). CMake verifies the exact libsodium static library digest `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9` before linking.

The implementation is isolated in [the standalone test project](../../../../tests/security/standalone/native_tuf/CMakeLists.txt) and is not included in the shipping graph. It reads a local JSON corpus only. It does not launch a target or contact a service.

## Evidence

Approved base: `6c2f15f98341060c2dc1714641f7a0b3eb7be492`.

Pinned lane used:

- Windows x64, MSVC 19.44.35230.0, Windows SDK 10.0.26100.0
- CMake 3.31.6-msvc6 and Ninja 1.12.1
- Go 1.27.4
- libsodium 1.0.22, preverified static library; CMake rechecked its SHA-256 at configure time
- nlohmann/json 3.12.0, source archive SHA-256 pinned in CMake

The Go `TestNativeVerifierParityCorpus` passed and emitted 31 temporary vectors, using Go-generated TUF signed metadata and a synthetic payload. The original C++ comparison retained the nine cases that enter the selected prefix. This revision adds four Go-oracle cases for unsupported and malformed `spec_version`, globally duplicated signature key IDs, and a malformed unauthorized signature. The C++ test now compares all 13 selected prefix cases:

- Two valid cases, `accepted` and `reencoded-canonical-json-signature`, passed the root, timestamp and snapshot checks. The SHA-256, byte length and version for all three roles matched the Go oracle's `Verified.Roles` identities. The re-encoded timestamp retained its signature after member reordering and whitespace changes.
- Seven negative cases matched the Go oracle's stage and error category: wrong enrolled-root bytes, wrong timestamp signer, mixed snapshot, malformed JSON, duplicate member, expired timestamp and timestamp-expiry equality.
- Three local parser checks rejected duplicate keys, nesting deeper than 24, and metadata larger than the timestamp byte bound.

The four new negative vectors all matched the Go stage/category as `metadata/metadata`. The pinned go-tuf v2.6.0 rules are enforced for root, timestamp and snapshot envelopes: `spec_version` must contain two or three dot-separated ASCII-decimal components and major version `1`; every signature entry is parsed before role threshold use, and key IDs must be unique across the full envelope. Hex syntax is validated even for an unauthorized key ID.

**PASS — build:** standalone `native_tuf_profile_test.exe` compiled under the pinned MSVC lane.

**PASS — selected Go-prefix differential:** 13 of 13 selected Go vectors matched the reported prefix outcome; both positive vectors matched exact root/timestamp/snapshot identities.

**PASS — parser bounds:** duplicate, depth and size self-checks rejected the inputs.

For the prefix-parity revision run, the temporary test executable SHA-256 was `cf07e105a3801b98855be01192fb491b51d3fb3412ba5793678f82652530cee1`. The generated ephemeral 31-vector corpus SHA-256 was `ec0eb9c47b12670dce27b9ff959c1b1f8931f03e4a48b2d8799955e9261e93b0`. These hashes identify this test run only; neither file is a release artifact.

## Semantics exercised

- Exact enrolled-root byte length and SHA-256 binding to the Go state record.
- Root layout and authorized root self-signature threshold, including the fixture's 2-of-3 root role.
- Timestamp signature verification under the enrolled root's timestamp role.
- Snapshot signature verification under the enrolled root's snapshot role.
- Ed25519 public-key and signature admission with libsodium point validation and canonical scalar checks, followed by detached signature verification.
- Go TUF canonical signed-data behavior for this ASCII metadata slice: sorted object keys, compact form, and string escaping for quotes and backslashes.
- Root/timestamp/snapshot expiry checks and the timestamp expiry equality boundary.
- Exact timestamp-to-snapshot SHA-256, byte-length and version binding.
- Bounded JSON input, a 24-level nesting ceiling, an event ceiling and duplicate-key rejection.

## Not run and blocked

**NOT_RUN — remaining 18 Go vectors:** the full native differential process contract, TUF targets and terminating channel roles, signed compatibility/profile fields, assignment applicability, runtime target hash/length and payload binding, host/profile rejection, root rotation, durable role/promotion floors, clock rollback and state mutation.

**Known differential gaps outside the selected prefix:** the expanded cases do not qualify the full native differential process contract, TUF targets and terminating channel roles, signed compatibility/profile fields, assignment applicability, runtime target hash/length and payload binding, host/profile rejection, root rotation, durable role/promotion floors, clock rollback or state mutation. The envelope checks are bounded to the root/timestamp/snapshot feasibility slice and are not a provider qualification.

**BLOCKED — native provider qualification:** this prefix prototype does not qualify as a TUF provider or authorize changing the release path. The current ADR-005 selects the maintained Go TUF implementation. Replacing it with a first-party bounded native TUF profile requires an ADR-005 architecture-policy amendment, contract-steward and affected-consumer review, expanded unchanged-Go differential vectors, and independent security review before any cutover. No contract, ADR, trust state, service or runtime policy was changed here.

Canonical Stage 0/G2, canonical G4, reference G3/G4 and distribution retain their recorded blocked/no-go status.

## Reproduction

Run from the repository root in the S09 sibling-worktree layout. The single script below creates a fresh oracle corpus, configures the standalone test project under the pinned x64 MSVC lane, builds it, and compares the selected prefix cases.

```powershell
$repo = (git rev-parse --show-toplevel).Trim()
$worktrees = Split-Path $repo
$s09Out = Join-Path $worktrees 'standalone-s09/out'
$go = Join-Path $s09Out 's09-helper-tools/go-extract/go/bin/go.exe'
$corpus = Join-Path $repo ('out/s09-native-tuf-parity-' + [guid]::NewGuid().ToString('N') + '.json')
New-Item -ItemType Directory -Force (Join-Path $repo 'out') | Out-Null
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = $corpus
& $go test ./tests/security/release/tuf -run '^TestNativeVerifierParityCorpus$' -count=1
if ($LASTEXITCODE -ne 0) { throw 'Go parity corpus generation failed' }
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_CORPUS

$programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
$vs = Join-Path $programFilesX86 'Microsoft Visual Studio/2022/BuildTools'
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$sodium = Join-Path $s09Out 's09-libsodium-1.0.22/libsodium-1.0.22'
$source = Join-Path $repo 'tests/security/standalone/native_tuf'
$build = Join-Path $repo 'out/s09-native-tuf-cpp'
$include = Join-Path $sodium 'src/libsodium/include'
$library = Join-Path $sodium 'bin/x64/Release/v143/static/libsodium.lib'
$exe = Join-Path $build 'native_tuf_profile_test.exe'
$command = 'call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $source + '" -B "' + $build + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9 && "' + $cmake + '" --build "' + $build + '" --parallel 2 && "' + $exe + '" "' + $corpus + '"'
& cmd.exe /d /s /c $command
if ($LASTEXITCODE -ne 0) { throw 'Native prefix comparison failed' }
```

## Rollback and next action

Rollback is a revert of this test-only commit. It changes no trust state, shared contract, provider selection, shipping target, service or game installation. The S09 handoff owner can embed this report path and request an architecture-policy decision; do not activate or substitute a provider from this evidence.
