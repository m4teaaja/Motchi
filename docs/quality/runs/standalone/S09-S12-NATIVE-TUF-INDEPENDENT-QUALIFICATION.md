# S12 independent native TUF qualification review

**Date:** 2026-12-02 (Europe/Berlin). **Reviewer:** Sol, independent S12 security review. **Scope:** synthetic, owned standalone metadata and test executables only. This record changes no verifier, contract, helper, service, runtime, release setting or trust state.

## Decision

| Disposition | Result |
| --- | --- |
| Test-only native implementation | **FAIL** for complete Go equivalence at this checkpoint: a newly reproduced timestamp lexical case is accepted by Go and rejected by native. **PASS** for the named 60-vector subset, eight state fixtures and 955 primitive rows. Continued isolated engineering is appropriate. |
| Native provider qualification | **BLOCKED** by the confirmed parity gap, unqualified aggregate cryptographic workload, missing whole-graph strict admission negatives, durable trust-state evidence, exact Windows package and signed inventory evidence. |
| Provider substitution and cutover | **BLOCKED**. Keep the Go verifier path and current trust state/floors. No helper replacement, activation, policy change, promotion or distribution is authorized. |
| P5 composed standalone acceptance | **NOT_RUN**. This review did not execute a signed startup, download, launch, service transaction or game path. |

The recommended next bounded assignment is **targeted native parity remediation and qualification evidence**, beginning with Go timestamp lexical normalization and an explicit, measured signature-work budget. Durable trust-state implementation and evidence integration follow only after that review. The 60 passing cases demonstrate useful bounded coverage; they do not prove complete security equivalence.

## Checkpoints and source identity

| Item | Independently verified identity |
| --- | --- |
| Hardening branch, local and `origin` | `codex/s09-native-tuf-hardening` at `c0a2e3f67fbdf224ffea7e8ab3bdf52aa3e25122` |
| Strict branch, local and `origin` | `codex/s09-strict-ed25519` at `dde44fec06b4807e04734082b3690ae5eca58e4b` |
| Merge base | `6c2f15f98341060c2dc1714641f7a0b3eb7be492` |
| Native source tree at hardening commit | `tests/security/standalone/native_tuf`: Git tree `76fcf7e791fb108ee2b1db8c2584ebf0115f4fe6` |
| Go `release/policy/tuf/ed25519.go` on **both** commits | Git blob `a4bd92699a62d4e299f4f452aaf42d38158e8fc5` |
| Go `release/policy/tuf/verify.go` on **both** commits | Git blob `1923961fb9ef3bb3169c2f33ab91ff9e174fe728` |
| Review branch | Clean, separate existing worktree `codex/s09-native-tuf-independent-review`, based on exact hardening commit. The branch was already checked out at the assigned path when this review began; it had no changes or remote counterpart. |

`git fetch origin`, `git ls-remote origin` and local `git rev-parse`, `git merge-base`, and `git ls-tree` supplied these checks. The branch differences from the common ancestor are the hardening native/tests/reports on one side and strict-policy proposal/reviews plus the authoring regression on the other. The two named Go implementation blobs are byte-identical as reported by the technical lead. Neither branch was merged.

## Independent reproduction

The Windows x64 build used MSVC 19.44.35230.0/toolset 14.44.35207, SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4, libsodium 1.0.22 and nlohmann/json 3.12.0. The local `cl.exe`, `link.exe`, CMake, Ninja, Go and libsodium static-library SHA-256 values matched the relevant lock/report pins: respectively `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226`, `49a5df25c3182a22684375b1d62a025016deffccea247894fe5ca2c85610c6a6`, `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec`, `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8`, `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`, and `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`. The native CMake file pins the nlohmann/json source archive SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`. All three native test images were freshly compiled from this worktree; no prior executable was reused.

Run root: this review worktree. `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`; all outputs were ignored under `out/s12-independent`. The exact command sequence, with paths resolved by these variables, was:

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
$out = Join-Path $root 'out/s12-independent'
$env:GOTOOLCHAIN = 'local'; $env:GOFLAGS = '-mod=readonly'; $env:GOWORK = 'off'
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = Join-Path $out 'oracle.json'
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
$src = Join-Path $root 'tests/security/standalone/native_tuf'
$nativeBuild = Join-Path $out 'native'
$stateBuild = Join-Path $out 'state'
$sigBuild = Join-Path $out 'signatures'
$sodiumHash = '44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9'
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + $src + '" -B "' + $nativeBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=' + $sodiumHash + ' && "' + $cmake + '" --build "' + $nativeBuild + '" --parallel 2 && "' + (Join-Path $nativeBuild 'native_tuf_profile_test.exe') + '" "' + (Join-Path $out 'oracle.json') + '"')
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + (Join-Path $src 'state') + '" -B "' + $stateBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release && "' + $cmake + '" --build "' + $stateBuild + '" --parallel 2 && "' + (Join-Path $stateBuild 'native_tuf_state_test.exe') + '" "' + (Join-Path $src 'state/oracle_vectors.json') + '"')
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = Join-Path $nativeBuild 'native_tuf_profile_test.exe'
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_CORPUS -ErrorAction SilentlyContinue
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& $go test -count=1 ./release/policy/... ./tests/security/release/tuf
& $go vet ./release/policy/... ./tests/security/release/tuf
& $env:ComSpec /d /s /c ('call "' + $vcvars + '" 10.0.26100.0 -vcvars_ver=14.44.35207 && "' + $cmake + '" -S "' + (Join-Path $root 'tests/security/release/tuf/native_signatures') + '" -B "' + $sigBuild + '" -G Ninja -DCMAKE_MAKE_PROGRAM="' + $ninja + '" -DCMAKE_BUILD_TYPE=Release -DMOTCHI_SODIUM_INCLUDE="' + $include + '" -DMOTCHI_SODIUM_LIBRARY="' + $library + '" -DMOTCHI_SODIUM_LIB_SHA256=' + $sodiumHash + ' && "' + $cmake + '" --build "' + $sigBuild + '" --parallel 2')
$env:MOTCHI_STRICT_ED25519_TEST_EXE = Join-Path $sigBuild 'strict_ed25519_comparison.exe'
& $go test -count=1 -run '^TestStrictEd25519Comparison$' -v ./tests/security/release/tuf
```

The strict commit was separately extracted with `git archive --format=tar -o out/s12-independent/strict.tar dde44fec06b4807e04734082b3690ae5eca58e4b`, then unpacked under ignored `out/s12-independent/strict-source`. From that isolated source's `tests/integration/service`, pinned Go ran `go test -count=1 -timeout=120s -run '^TestAuthorizedHigherOrdinalAndChannelVersionRebindSameRuntime$' -v .` with the same Go environment.

| Check | Result and evidence |
| --- | --- |
| Fresh Go oracle | **PASS**, 60/60 named cases; generated corpus SHA-256 `583815e31e6cc46be8dad1be6066570dc4ed0e7f6ab4ee8d9ec7165d36aace94`. |
| Native file-mode comparator | **PASS**, 60/60 complete metadata/state/payload results; 14 accepted, six payload rejection cases and canonical/JSON/hash self-checks. Fresh PE SHA-256 `ad70901a882011b4f3edccb7395e8b28de3364c2bc906828e5fe453803968ccb`. |
| Go-launched native stdin | **PASS**, 60/60 independently regenerated vectors and full result/state comparisons. |
| Native in-memory state suite | **PASS**, eight Go-oracle fixtures plus compiled boundary self-checks. Fresh PE SHA-256 `c9d3368774826d733e3e290b1a772155b86f173596fc5221eb208bb5a344c0c5`. This is not durable-state qualification. |
| Scoped Go release-policy/TUF/security tests and vet | **PASS**, all named packages and vet. |
| Strict primitive admission | **PASS**, 955 Go/native decisions on the pinned corpus (SHA-256 `497283a3180b93273d0ee39e8b32bd7de49f3372e677d5df1eb0498879b2651e`). Fresh comparator PE SHA-256 `ded0c76aba3783da0636bff9d9db7db9d0c6b855287c7fd525634b9804a78d05`. This is primitive, not whole-graph proof. |
| Authorized higher-ordinal authoring regression | **PASS** on the exact archived strict commit. The same runtime bytes acquire a new signed Dev/test assignment and higher channel-role version/ordinal; same-ordinal re-sign is rejected before the injected gate. The archive SHA-256 was `9325838826a0f064811cdec684cc339d16b87246d3a071baf30d935373824169`. This is disposable Dev authority, not real owner authentication. |

## Previous finding dispositions

| Earlier finding and record | Current status | Exact-current-source basis |
| --- | --- | --- |
| S12 prefix accepted duplicate authorized or unauthorized signature IDs, malformed unauthorized signature and unsupported spec major | **RESOLVED** | `metadata.cpp:706-765` validates the whole signature envelope and spec before threshold use; current 60-case differential includes all four negatives. |
| S12 prefix only matched selected cases; typed canonicalization, target/delegation, rotation and state floors were not complete | **PARTIAL** | `metadata.cpp:410-673`, `821-951`, `1252-1435` and `state.cpp` now implement and pass the 60-case graph/state subset. New timestamp mismatch below disproves full equivalence; durable state is not implemented. |
| S00 steward: policy-only schema compatibility and renewal/channel-identity distinction | **PARTIAL** | Reviewed strict proposal and unchanged v1 schema; authoring regression supports higher ordinal, but proposed clause is inactive and golden/contract adoption is still required. |
| S05 and S11: positive higher-ordinal changed-channel signed assignment absent | **RESOLVED** | `34daf70` regression present at strict head `dde44fe`; isolated rerun passed through Author and signed inventory, binding two audit records in synthetic Dev/test scope. Real authority is separate. |
| S11: Beta/Stable approval-gate authenticity and real candidate authority unproven | **OPEN** | New test covers injected `automation-dev` only; no authenticated owner approval, Beta/Stable positive publication or production inventory. |
| S05/S11/S12: incumbent root, signer and authorized signed-inventory migration preflight absent | **OPEN** | No authorized root/metadata/signer inventory was supplied; synthetic keys cannot answer the transition question. Do not reset or lower floors. |
| S05/S11: durable/protected trust-state and exact-candidate Q01/Q12/recovery evidence absent | **OPEN** | Current native `state.cpp` is an in-memory mirror. No exact shipping candidate, persistent storage, interrupted recovery or Q01/Q12 artifact was exercised. |
| S12: 955-row primitive comparison and strict Go admission were scoped, not whole native TUF graph equivalence | **PARTIAL** | Primitive comparison and 60 cases pass; graph-level invalid authorized keys/signatures across all roles and live root transition remain unqualified. |

## Code audit and targeted adversarial findings

**Confirmed P2 — Go/native timestamp lexical parity failure.** `metadata.cpp:326-335` rejects fractional seconds longer than nine digits. In a temporary test-only Go probe, I changed the accepted corpus timestamp's `expires` spelling from its whole-second `...Z` to the same instant with `.0000000000Z`, leaving the genuine signature unchanged. Go's `tuf.VerifyApplicable` accepted the changed timestamp and returned a verified target: its typed `time.Time` canonical signed representation normalizes that fraction. The fresh native PE returned `{"stage":"metadata","error":"metadata","targetRequests":0,"verified":null}` with unchanged input state. The mutated input SHA-256 was `86785a1a7743a63450cb2d2015fe6371675e2576502821bda565f5e593ba32f3`. The temporary probe source SHA-256 was `2f6db033c8371fda8f0e16d224044b8561bee6e0e2410d065dd2d18086fc2d67`; it was removed before commit. This is a confirmed rejection of Go-valid signed metadata, an availability/cutover compatibility defect. It does **not** show acceptance of a bad signature. A permanent differential case and a bounded, reviewed parser correction belong to S09/S05, followed by independent rerun.

**P2 qualification gap — aggregate signature work is not bounded by the 64-entry fixture.** `metadata.cpp:38-41` defines document, SAX event, depth and canonical-byte limits; `metadata.cpp:766-770` indexes signature IDs once, so lookup is expected constant time. But `verifyRole` at `metadata.cpp:821-853` canonicalizes the full signed document and walks every authorized key ID, validating key material and, when a signature is present, calling Ed25519 verification over the full canonical message. It does not stop after the threshold and has no explicit per-document authorized-key, signature-verification or aggregate canonical-byte-work counter. The root/role layouts repeat key validation at `metadata.cpp:857-951`; rotation reopens roots and verifies both thresholds. The document byte caps (512,000 root; 16,384 timestamp; 2,000,000 snapshot; 5,000,000 targets and channel each), one-million SAX events and 32 MiB canonical buffer make the input finite, but do not establish an acceptable cryptographic CPU/time budget. The indexed lookup resolves the earlier repeated signature scan; the 64 unauthorized entries do not exercise many *authorized* verifications. No measured denial of service or unbounded loop is claimed. A narrowly generated, signed many-key graph and measured worst-case Windows budget are **NOT_RUN**; this is a provider-qualification blocker, and any new profile admission cap needs steward review.

The other prioritized paths had no confirmed new defect in the reviewed scope: unsigned values are range-checked before signed conversion (`metadata.cpp:266-275`, `state.cpp:18-27`); known typed fields and Go-style unknown-extension number normalization are separated (`metadata.cpp:410-455`); calendar components and year 0000–9999 use checked dates and `(seconds,nanos)` expiry (`metadata.cpp:312-406`); the state clock uses checked Unix-nanosecond endpoints and regression policy (`state.cpp:294-390`); expiry equality is rejected at chain/applicability (`metadata.cpp:1243,1330,1383`); libsodium admits canonical prime-order public keys and R with canonical S (`metadata.cpp:796-811`); root and delegated layouts prevent duplicate public-key contribution (`metadata.cpp:857-951`); rotation checks old and next thresholds consecutively (`metadata.cpp:1393-1435`); declared metadata and target hashes, assignment identity/ordinal, cross-channel role floors and rejected-state preservation are covered by source review and named cases. These observations support the tested scope, not untested whole-graph adversarial parity or durable state.

## MOT-004 timestamp lexical parity follow-up · 2026-12-04

**Disposition:** **PASS** for the exact historical `.0000000000Z` Go/native regression at test commit `c6bc4a26279c20ef55571b1ac99b601a159f0d39`; the verifier implementation is unchanged from baseline `f8f2be1f60e7748b858fc16cd29483ba3d1c3b58`. The permanent differential case mutates only the timestamp `expires` spelling from its whole-second form to the same instant with ten zero fractional digits, leaving the genuine timestamp signature unchanged. Go 1.27.4 accepts the vector, and a freshly built native comparator returns the exact same complete result and state. Thus the reported lexical mismatch is resolved by the native parser present in the baseline implementation. This test evidence does not establish broader equivalence or lift any qualification/cutover gate.

**Reproduction environment:** Windows x64, Go 1.27.4 (`GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`), MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, libsodium 1.0.22 with pinned static-library SHA-256 `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`, and the CMake-pinned nlohmann/json 3.12.0 archive. Comparator PE SHA-256: `68f855fcdba2e44ccee6092761067010500c136e81778f1ee4d4fb646e76c9d3`. In the same verified run, the generated 62-vector Go oracle corpus at `out/mot004-timestamp/oracle.json` has SHA-256 `7feac9ed9e0e68ccac9a2b016a049f9da270cb242f14096f7f45571406d8980e`; captured output `out/mot004-timestamp/differential-verified.log` has SHA-256 `8ef5f371cb733f28eff8388a2fde532467bcc2aa48ffb6cd62f9c072039dea11`.

**Exact differential command:**

```powershell
$root = (git rev-parse --show-toplevel).Trim()
$tools = Join-Path (Split-Path $root) 'standalone-s09/out'
$go = Join-Path $tools 's09-helper-tools/go-extract/go/bin/go.exe'
$out = Join-Path $root 'out/mot004-timestamp'
$env:GOTOOLCHAIN = 'local'; $env:GOFLAGS = '-mod=readonly'; $env:GOWORK = 'off'
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = Join-Path $out 'oracle.json'
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = Join-Path $out 'native/native_tuf_profile_test.exe'
Remove-Item $env:MOTCHI_NATIVE_VERIFIER_CORPUS -ErrorAction SilentlyContinue
& $go test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
```

Result: **PASS**, all 62 vectors (61 baseline plus the new case) compared through the freshly built native `--parity-stdin` process, including `timestamp-expiry-ten-zero-fraction`; Go/native verified JSON, error/stage, target request count and trust-state snapshots matched. The output log and generated corpus hashes above were captured from this same execution. Additional checks **PASS**: `go test -count=1 ./release/policy/... ./tests/security/release/tuf`, `go vet ./release/policy/... ./tests/security/release/tuf`, and `git diff --check`. Output and ignored build artifacts were retained locally under `out/mot004-timestamp`; they are not committed. Provider qualification and cutover remain **BLOCKED** for the independent gaps listed above; P5 composed acceptance remains **NOT_RUN**.

## Policy, gates and handoff

The S00 steward and CI review, S05 consumer review, S11 operations review and prior S12 independent review are usable as scoped review evidence. The strict branch adds a positive disposable Dev authoring regression without changing active policy or the two named Go blobs. The proposed ADR-005 strict clause remains review-only. S00 must coordinate the steward-owned contract amendment and updated signature-policy golden fixtures/tests after affected consumers review the **final combined** candidate, including this parity finding and the regression; prior reviews at `0010f308` do not automatically approve a changed effective provider or final merged source. No amendment or frozen contract was edited here.

Before native provider qualification, require: (1) remediated timestamp parity and targeted signed adversarial corpus, including numeric/extension and distant-date boundaries; (2) measured many-authorized-key aggregate work and a reviewed bound; (3) whole-graph strict admission/threshold/rotation negatives against the exact strict Go oracle; (4) durable locked state with corruption, interruption, rollback and rejected-byte preservation evidence; (5) final Windows ABI/CFG/CET, dependency/provenance/SBOM, exact-candidate Q01/Q10/Q12 and CI review; and (6) authorized incumbent/standby/successor signer and pinned signed-inventory preflight. The final provider must preserve the exact channel role, assignment, target, time and cross-channel floors. The owner-authenticated Beta/Stable gate and protected trust placement remain separate release requirements. P5, live S09, game and production acceptance remain **NOT_RUN** or **BLOCKED** as their prerequisites dictate; canonical Stage 0/G2 and G4 remain **BLOCKED / NO-GO**, reference G3/G4 **BLOCKED**, and production distribution **NO-GO**.

Only this review record is handed off for commit. No A/B reference code or external artifact was copied. The temporary probe was deleted; ignored local build/corpus outputs contain disposable public test material only. Rollback is a scoped revert of this documentation commit. The S09/S05 owner should take the targeted remediation assignment; S00 owns any admission-policy/golden change; S11 owns release/candidate authority; S12 independently rechecks the exact repaired SHA. No next session starts automatically.
