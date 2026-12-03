# Native TUF aggregate signature work qualification

**Classification:** PASS for the named owned synthetic fixture; BLOCKED for an owner-approved runtime budget and any provider qualification.

**Source baseline:** `46222ebccc9bdc3f11c37aa6d6e6ca0c0f26768d` (`codex/s00-helper-pe-hardening`).

**Run source:** branch `codex/s09-aggregate-work-qualification`; exact source commit is recorded in the handoff after commit.

## Fixture and result

The test generated 27 disposable Ed25519 keypairs in memory: 21 keys in the final seven-role profile (root, timestamp, snapshot, top-level targets, and stable, beta, and dev delegations), plus three keys for each of the two prior root generations. Each role had a 2-of-3 threshold. The signed top-level graph declared all three delegations; this request selected the dev channel and included its disposable runtime target and signed assignment companion. Two consecutive root rotations each required both the prior-root and new-root thresholds.

The exact Go oracle (`release/policy/tuf`) accepted both consecutive rotations and the full final graph. The native test verifier accepted the same fixture and counted **22 signature checks / 56,452 signed bytes**: 12 rotation checks and two checks each for root, timestamp, snapshot, top-level targets, and the selected dev channel. All three delegation descriptors were present in the signed top-level metadata; only the selected dev channel metadata is verified on this request path, as defined by the verifier contract.

Both implementations rejected a root rotation missing the old-root threshold and a dev channel signed below threshold. Native results reported `activated:false`. This test-only mode has no trust-state persistence or activation path, so state publication is **NOT_RUN** and no claim is made about durable publication behavior.

## Bounds and interpretation

The fixture stayed within existing owned-profile bounds: root metadata 512,000 bytes; timestamp 16,384; snapshot 2,000,000; targets/delegated targets 5,000,000; assignment 8,192; strict JSON events 1,000,000; canonical metadata 32 MiB. Current verifier code has no explicit authorized-key/signature-count cap. This finite workload demonstrates agreement and measured work for the stated graph and threshold profile. It is not a worst-case bound, production budget, or authorization to add a count limit. An owner decision is still required to establish an aggregate authorized-key profile limit or runtime budget.

## Commands and artifact identities

- **PASS:** Clean build via the pinned Visual Studio 2022 `VsDevCmd.bat -arch=amd64 -host_arch=amd64`, then `cmake --build out/s09-aggregate-work-qualification-native --target native_tuf_profile_test`; MSVC 19.44.35207 x64, Windows SDK 10.0.26100.0, CMake 3.31.6, Ninja, C++20 Release, hardening enabled. A clean-build attempt outside the Visual Studio developer environment failed to locate standard-library headers; the same clean build passed after initializing the locked compiler environment.
- **PASS:** `go test ./tests/security/standalone/native_tuf/oracle -count=1 -v` with the pinned Go executable, `GOTOOLCHAIN=local`, `GOWORK=off`, and `GOFLAGS=-mod=readonly`. The Go test launched the native executable through `MOTCHI_NATIVE_TUF_AGGREGATE_EXE`.
- **PASS:** `git diff --check` (also required clean before commit).
- **NOT_RUN:** durable state publication, activation, real release metadata, runtime budget qualification, provider cutover, exact-package Q12, and game integration.

Go: `go1.27.4 windows/amd64`. CMake: `3.31.6-msvc6`. Native test executable SHA-256: `92aabd347ee73468a3aa0dc8c6ca2778e1624f1963c67911ae523eaf2513a026`. Static libsodium 1.0.22 SHA-256: `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`.

The fixture and instrumentation are test-only under `tests/security/standalone/native_tuf/`. No external/reference source, production key, service, runtime, release policy, shared contract, signer or provider-cutover code was changed.
