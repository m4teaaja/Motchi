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
