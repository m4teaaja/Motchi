# Native TUF aggregate signature work qualification

**Classification:** PASS for the named owned synthetic fixture; BLOCKED for an owner-approved runtime budget and any provider qualification.

**Independent review:** [S09 aggregate work review, findings 1–3](https://github.com/m4teaaja/Motchi/blob/8a52ed8fdd00014ee4f8c8c407c7d1d9023c3008/docs/handoffs/S09-AGGREGATE-WORK-REVIEW.md). This revision addresses all three findings.

**Source baseline:** `46222ebccc9bdc3f11c37aa6d6e6ca0c0f26768d` (`codex/s00-helper-pe-hardening`).

**Implementation source:** `1525327f1673bec88d12049adc493e4318a2261d` on `codex/s09-aggregate-work-qualification`.

## Fixture and result

The test generated 69 disposable Ed25519 keypairs in memory. Across the three root documents and the final signed delegation descriptors, 45 distinct keys were embedded. The seven-role profile (root, timestamp, snapshot, top-level targets, and stable, beta, and dev delegations) used 2-of-3 thresholds. The signed top-level graph declared all three delegations; this request selected the dev channel and included its disposable runtime target and signed assignment companion. Two consecutive root rotations each required both the prior-root and new-root thresholds.

The exact Go oracle (`release/policy/tuf`) accepted both consecutive rotations and `VerifyApplicable` accepted the full final graph. The test asserted exact runtime target and assignment target identities in both the Go result and native result. The native test verifier accepted the same fixture and counted **22 signature checks / 58,504 signed bytes**: 12 rotation checks and two checks each for root, timestamp, snapshot, top-level targets, and the selected dev channel. Three repeated runs each returned this exact count for the same native executable SHA-256 `6164b62b8365fd51465f21bf9c0167ec3edec2e58bcd99e03dd6116769793b82`. All three delegation descriptors were present in the signed top-level metadata; only the selected dev channel metadata is verified on this request path, as defined by the verifier contract.

Both implementations rejected a root rotation missing the old-root threshold with signature failure in the rotation phase. Both rejected a dev channel signed below threshold with signature failure in the channel phase; native counted 21 checks through that rejection. Native success and failure results reported `activated:false`. This test-only mode has no trust-state persistence or activation path, so state publication is **NOT_RUN** and no claim is made about durable publication behavior.

## Bounds and interpretation

The fixture stayed within existing owned-profile bounds: root metadata 512,000 bytes; timestamp 16,384; snapshot 2,000,000; targets/delegated targets 5,000,000; assignment 8,192; strict JSON events 1,000,000; canonical metadata 32 MiB. Current verifier code has no explicit authorized-key/signature-count cap. This finite workload demonstrates agreement and measured work for the stated graph and threshold profile. It is not a worst-case bound, production budget, or authorization to add a count limit. An owner decision is still required to establish an aggregate authorized-key profile limit or runtime budget.

## Late-threshold workload increment · 2026-12-03

**Implementation branch:** `codex/mot-004-native-workload`
**Starting SHA:** `54ac431fd0206ef409ba46a23136ed10fd038de6`
**Scope:** Test-only native TUF aggregate verifier and Go oracle under `tests/security/standalone/native_tuf/`. The existing 22-check / 58,504 signed-byte assertion remains unchanged.

The new synthetic case signs each 2-of-3 root threshold with three keys, then replaces the first key's signature with a well-formed signature over a different message. This forces successful root checks to reach the final key while preserving Ed25519 encoding and the verifier's normal rejection path. It covers the enrolled root and both consecutive rotations, then compares the accepted final graph's native result with Go `VerifyRotation` and `VerifyApplicable`. The negative case succeeds late through the old-root threshold on rotation two, then has only one valid new-root signature and fails that threshold. Both paths assert no activation. The same accepted request is submitted twice and its complete decoded result (including counters and identities) is compared for determinism.

Native aggregate output now reports outer request bytes parsed, raw metadata bytes parsed, canonical bytes emitted, signature checks and signed bytes checked, accumulated over all work reached before success or failure. These are diagnostic counts; no time target, profile cap, budget, state publication, activation, provider change or qualification is claimed.

- **NOT_RUN:** Go test/build and native rebuild could not run because Go/gofmt, CMake/Ninja and MSVC are unavailable in this worktree environment. Hosted CI and a pinned Windows rebuild are required before treating the assertions as executed evidence.
- **PASS, source hygiene only:** `git diff --check`.
- **BLOCKED:** Owner-approved aggregate profile and runtime budget remain blocked. This increment makes no profile or release decision.

## Commands and artifact identities

- **PASS:** Clean native rebuild via the pinned Visual Studio 2022 `VsDevCmd.bat -arch=amd64 -host_arch=amd64`, then `cmake --build out/s09-aggregate-work-qualification-native --clean-first --target native_tuf_profile_test`; MSVC 19.44.35207 x64, Windows SDK 10.0.26100.0, CMake 3.31.6, Ninja, C++20 Release, hardening enabled.
- **PASS:** `go test ./tests/security/standalone/native_tuf/oracle -run '^TestAggregateAuthorizedSignatureWork$' -count=3 -v` with the pinned Go executable, `GOTOOLCHAIN=local`, `GOWORK=off`, and `GOFLAGS=-mod=readonly`. All three runs matched 22 checks / 58,504 signed bytes and asserted Go/native target and assignment identities plus exact negative phases/reasons. The Go test launched the native executable through `MOTCHI_NATIVE_TUF_AGGREGATE_EXE`.
- **PASS:** `git diff --check` (also required clean before commit).
- **NOT_RUN:** durable state publication, activation, real release metadata, runtime budget qualification, provider cutover, exact-package Q12, and game integration.

Go: `go1.27.4 windows/amd64`. CMake: `3.31.6-msvc6`. Native test executable SHA-256: `6164b62b8365fd51465f21bf9c0167ec3edec2e58bcd99e03dd6116769793b82`. Static libsodium 1.0.22 SHA-256: `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`.

The fixture and instrumentation are test-only under `tests/security/standalone/native_tuf/`. No external/reference source, production key, service, runtime, release policy, shared contract, signer or provider-cutover code was changed.

## MOT-004 high-authorized-key workload execution · 2026-12-04

**Classification:** PASS for the named owned synthetic fixture and focused Go oracle checks. **BLOCKED** for an owner-approved aggregate work/runtime budget and native provider qualification. This is one finite synthetic characterization, not a budget, profile cap, worst-case, provider qualification or product acceptance.

**Assigned worktree and source:** `codex/s09-native-tuf-high-key-workload`, baseline `45c2d7b482f6e149ec00b5bb15436d207624b9d4`. The test file after pinned Go formatting has SHA-256 `37fc283ee44d3164ba9f0198fd94bd484e5b19d6c11b60b733d9c3292192d4e9` (Git blob `2aa2283c5c54f10c16369967d83581a2a6205f23`). The repository-local toolchain lock SHA-256 is `052996f00b40a2b81dc0e7b47e3875f92566a59dc251a7309a81c9ae274dbad1`.

**Fresh native artifact:** `out/s09-native-tuf-high-key-workload/native/native_tuf_profile_test.exe`, SHA-256 `334e97409bf3540e707b95e8421ca08079d92ea489119825c1fed2c5b8c2872d`, 932,864 bytes. Build output is `out/s09-native-tuf-high-key-workload/native-build.log`; focused test output is `out/s09-native-tuf-high-key-workload/aggregate-tests.log`; vet output is `out/s09-native-tuf-high-key-workload/go-vet.log` (empty output, exit 0). CMake configured the source-pinned nlohmann/json 3.12.0 dependency with SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa` and rechecked the libsodium static-library digest at configure.

**Pinned identities:** Visual Studio Build Tools 2022 17.14.37906.3; MSVC 19.44.35230.0/toolset 14.44.35207, `cl.exe` SHA-256 `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226`, linker SHA-256 `49a5df25c3182a22684375b1d62a025016deffccea247894fe5ca2c85610c6a6`; Windows SDK 10.0.26100.0 / FXC 10.0.26100.9457, SHA-256 `3c1d8f3aa0d1c970732f14d61d3a4b5dfa8ca4b7c81d567643f39f6cef412010`; CMake 3.31.6-msvc6 SHA-256 `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec`; Ninja 1.12.1 SHA-256 `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8`; Go 1.27.4 windows/amd64 executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`, archive SHA-256 `178ab98950ac69ab25069307dc6ade79f3816e414cce95b4da166a115cde1e7e`; static libsodium 1.0.22 SHA-256 `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`. Each locked tool/archive digest matched the repository lock before use.

**Commands and results:** `gofmt -w tests/security/standalone/native_tuf/oracle/aggregate_work_test.go` **PASS**. A fresh CMake configure and `cmake --build out/s09-native-tuf-high-key-workload/native --clean-first --parallel 2 --target native_tuf_profile_test` using pinned Ninja/MSVC and the verified libsodium input **PASS**. `go vet -mod=readonly ./tests/security/standalone/native_tuf/oracle` with `GOTOOLCHAIN=local`, `GOWORK=off`, and `GOFLAGS=-mod=readonly` **PASS**. `go test -mod=readonly -count=1 -v ./tests/security/standalone/native_tuf/oracle -run '^(TestAggregateHighAuthorizedKeyWork|TestAggregateLateThresholdWork|TestAggregateAuthorizedSignatureWork)$'` with `MOTCHI_NATIVE_TUF_AGGREGATE_EXE` set to the fresh executable **PASS** for all three tests. `git diff --check` **PASS**. CTest **NOT_RUN**; this focused Go harness directly launches the native comparator. The captured build and test logs are under the unique `out/` path above.

**High-key output:** The acceptance request used 32 authorized keys per role and late successful checks across two consecutive root rotations and the traversed final roles. Native and Go accepted the same identities, with `activated=false`: request 382,468 bytes, SHA-256 `448ccb249b41b02ec6a90497e21aa1e8d4ca284d83a505e7bc032c41843e2e36`; raw metadata 286,421 bytes; canonical output 402,969 bytes; 352 checks / 8,473,376 signed bytes (rotation 192, root 32, timestamp 32, snapshot 32, targets 32, channel 32). The measured native subprocess round trip was 182.9397 ms for acceptance and 183.1914 ms for the insufficient-channel-threshold rejection; these are single-run characterization observations, not targets or budgets. Rejection request was 382,184 bytes; raw metadata 286,207; canonical bytes 402,969; 351 checks / 8,471,656 signed bytes (channel 31, remaining phases identical), with `activated=false`.

For this randomized execution the raw metadata SHA-256 values were: root1 `640c461980221e799244e598751e16747be5f3925001c7809d49893bf73641b7`; root2 `a3d45badb3e6be99e77d37d932880bf4e44c8ade16b163f82645ba6c14db335c`; root3 `eaae0aab7c3ea38cf9746c4c9ec15b2ae8ea3ca0852d2186000221909039f182`; timestamp `39a3aaab3d42bbb4ed99a89704c20415f5b3aeb78272f17fc52d186aa490d464`; snapshot `13c51420e269b0407ee442786d1478aeca141cbda73a2d629fc4acf9e75b0a14`; targets `7b278d4a5d027d445b6d45b00fe07f670adc03498cd104b3be734d02a4ce8a19`; channel `9497815e43f446dd3e155df08a5fe03ffba68df6d151635d4b6e49ac3cba8176`.

The baseline workload remained **PASS** at 22 checks / 58,504 signed bytes; the late-threshold workload remained **PASS** at 33 checks / 87,756 signed bytes on acceptance and 17 checks / 58,191 signed bytes on its rotation rejection. Peak process memory **NOT_RUN** (no safe peak sampler in this harness). Durable publication, activation/state behavior, runtime budget, profile limit, provider cutover, exact-package Q12, and game/product acceptance remain **NOT_RUN/BLOCKED** as applicable; this work changes none of them.

## MOT-004 exact-counter assertion rerun · 2026-12-04

**Scope:** Added exact acceptance/rejection signature-check totals, phase maps, canonical signed-byte formulas and submitted raw-metadata byte totals to `TestAggregateHighAuthorizedKeyWork`. Both requests are executed twice; stable decoded native result fields (including phase maps and counters) must compare equal. Per-call elapsed observations are logged separately and excluded from equality. No policy, runtime or provider behavior changed.

**Source and artifact:** Formatted test source SHA-256 `384dd3b553d983ad6aac0fe8109945a77ab8b271816b001ff3d9f41e5f5df71c`. The fresh native comparator from this worktree was reused and rechecked at SHA-256 `334e97409bf3540e707b95e8421ca08079d92ea489119825c1fed2c5b8c2872d`.

**Execution:** Pinned Go 1.27.4 `gofmt`, `go vet -mod=readonly ./tests/security/standalone/native_tuf/oracle`, and `go test -mod=readonly -count=1 -v ./tests/security/standalone/native_tuf/oracle -run '^(TestAggregateHighAuthorizedKeyWork|TestAggregateLateThresholdWork|TestAggregateAuthorizedSignatureWork)$'` with the native comparator **PASS**; `git diff --check` **PASS**. All three workload tests passed. High-key acceptance asserted 352 checks and exactly `rotation=192, root=32, timestamp=32, snapshot=32, targets=32, channel=32`, 8,473,376 canonical signed bytes, 382,468 request bytes and 286,421 raw metadata bytes. Rejection asserted 351 checks with the same phase map except `channel=31`, 8,471,656 signed bytes, 382,184 request bytes and 286,207 raw metadata bytes. Both outputs had 402,969 canonical bytes and `activated=false`; repeated request results were identical. This final randomized rerun's request digest was `4c13ce66be8e081f15ccc878dd85630a96d9da3d34c4ac7f08125ca8d9638e92`; the metadata hashes and one-call timing observations are in `out/s09-native-tuf-high-key-workload/aggregate-tests-exact-assertions.log` and are not acceptance criteria.

**Limits:** Owner-approved work/runtime budget and native provider qualification remain **BLOCKED**. Peak memory and product acceptance remain **NOT_RUN**. This characterization changes neither status.
