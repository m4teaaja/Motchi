# S09 standalone recovery run

**2026-12-02 · Europe/Berlin** · INT-01/INT-02 · source `227455fe53f1e94a19df7977309c2d8134358b3c`, native verifier tree `da1f6dbf4f06afc508b532113f1e2727a3eb8664`. Worktree baseline `dfcf1536a0c040cb40f6636c05ed16e5f43c4543` matches the published consolidated development candidate. Its verifier source starts from `86b7a7c3b3966b35384f2b1685a2910c8cd3bf8f`. The older integrated package record is `33a76e6429731d3050236afaaaae131c945f7f35`. The owner decision in `2371bd5e580bc34a10edc034de39a656cf02f1cf` was read on the fetched main ref.

## Authorization, download and cancellation

| Result | Scope |
| --- | --- |
| **PASS 4/4** | S09a over local HTTPS. The product provisioner and service code used a disposable signed Dev inventory, fake Discord, an in-memory service repository and fixture process custody. The accepted path transferred through verify, stage and consume. Denial returned Error 401 without requesting metadata or artifact bytes. Cancellation stopped a real response after one staged byte and observed the cancelled request, one correlated acknowledgement, zero custody confirmations and empty staging. The second allowed startup fetched a fresh target. |
| **PASS 6/6** | Selected service tests. Cold startup delivery quota, Discord lifecycle goldens, role hierarchy and live entitlement withdrawal, zero-byte denial after withdrawal, uncached verified stream and withdrawal during spool before response start. |
| **PASS** | Provisioner, release policy and TUF tests and vet. Included cancellation, late readiness and cleanup regressions and the frozen applicability checks. |

S09a signed payload SHA-256 `e8f7ace11c588999b875458540680a00e63e46583526f13feed65d7d32df2d83`, 59 bytes. This payload is fixture text. The exact executable launch and retirement from the earlier isolated run remains a separate PASS in the [S09 handoff](../../../handoffs/S09.md).

## Native verifier

Go oracle, native file mode and native stdin each passed **61/61**, including the signed timestamp fix. File mode matched 15 accepted outcomes and six payload failure outcomes. Native state passed **8/8** and both test images passed the existing PE scan. These are implementation-session results. Independent review of the corrected and optimized source is pending. The prior independent finding applies to its historical source.

`--role-work` runs five in-process samples per threshold using 64 authorized test keys and canonical signed data of 4,194,318 bytes. It times verification, including canonicalization and key binding, after fixture construction and signing.

| Threshold | Detached checks per sample | Signed bytes checked per sample | Min / median / max |
| --- | ---: | ---: | --- |
| 1 of 64 | 1 | 4,194,318 | 29.930 / 30.073 / 30.183 ms |
| 64 of 64 | 64 | 268,436,352 | 620.591 / 627.150 / 630.532 ms |

Duplicate and unknown authorized IDs after threshold and missing full-threshold signature all rejected at their expected stage and category. This is a direct role-level measurement. Full-graph cryptographic limits, including work before a threshold can be satisfied, still require S05 and S12 review. The optimized loop adds no new limit or signing policy.

## Startup, shutdown and Windows hardening

- **PASS 150/150 fixture executions.** Startup controller, runtime retirement and host lifecycle, readiness and quarantine repeated 30 times each. These runs exercise simulated generations and actual fixture cleanup. The 30 composed Windows process races are **NOT_RUN**.
- **FAIL 83/85 passed** on the locked Release nonforeground CTest run. `foundation_pe_hardening` failed the Go helper. The package-only scan reproduced the failure. Both C++ shipping images and the deliberate rejection fixture behaved as expected. `integration_overlay.warp.coalescing-and-idle` failed on one unexpected idle wake with zero renders or presents during the settled window. An isolated repeat passed twice and failed once with the same assertion. The separate `c4228cabaec5bf135a6f8a066aab857b3cced87f` S02 lane is earlier evidence for its own tree. Its idle changes are outside this source and must be integrated and tested by S02.
- **PASS** for the foundation self-test, 32/32, and dependency, path and CMake graph checks. The first path check found a machine-local example in the earlier differential report. The portable example passed the recheck with zero violations.
- **BLOCKED** for a verified standalone candidate. No enrolled Windows package passed the exact-package gate. Packaged startup and owned runtime exercise on the fresh shipping images, live browser/device sign-in, positive Stable/Beta lanes, full fault matrix and independent reproducibility remain **NOT_RUN**. This branch uses only local fixtures and leaves the incumbent release path in place.

## Exact artifact identities

Strict toolchain lock SHA-256 `052996f00b40a2b81dc0e7b47e3875f92566a59dc251a7309a81c9ae274dbad1`. Windows 11 x64 build 26100 and Intel i9-10850K. MSVC 19.44.35230.0, SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4 and the existing test-only libsodium 1.0.22 and nlohmann/json 3.12.0 pins.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| `motchi_provisioner.exe` | 14,593,024 | `9ccad05b69ce6eff4e505b86f7e359f3c017aa84b08d0a9fce5a971530ee834d` |
| `motchi_standalone_startup.exe` | 264,192 | `989b46e6985befb9fc76d7ed99b85d4850c1a57c82b599aafac4f697db825037` |
| `motchi_standalone.exe` | 807,936 | `3fe90243aced1fdb41602d61f6dbe4a3ce15eb8578e29e1670897cfde4685a59` |
| `native_tuf_profile_test.exe` | 919,040 | `8d483c41e46d9deeb574072d98af09d3d10dc7f931eb5d033221c582677d1c96` |
| `native_tuf_state_test.exe` | 485,888 | `0318022cacea94f61630e435c1268e9658dc04d0fc8f8d36d0e536e71ffb6c91` |
| Generated Go oracle | — | `373bcbc108fe4261f2fb9542c1448177d2ed93d9490a436cf38d128011cd0b5f` |
| Tracked native state corpus | — | `2fec90271897f22dfe624f9cb74df0bf4722221952c5a46f8abfd255ea737ee8` |

## Reproduction

Use the [pinned native build and Go setup](native-tuf-timestamp-performance.md#reproduction-and-compatibility-results) with the output root `out/s09-recovery`. Run from the repository root in the locked x64 developer prompt. Go uses `GOTOOLCHAIN=local`, `GOWORK=off` and `GOFLAGS=-mod=readonly`. The fresh joined build uses the default empty enrollment digest. Local transcripts under the output root include `ctest.log`, `warp-idle-rerun.log`, `lifecycle-repeat.log`, `parity-stdin.jsonl` and `role-work.log`.

```powershell
cmake --preset windows-msvc-release -B out/s09-recovery/windows
cmake --build out/s09-recovery/windows --parallel 4
ctest --test-dir out/s09-recovery/windows --output-on-failure -LE 'gpu-hw|foreground'
ctest --test-dir out/s09-recovery/windows --output-on-failure -R '^integration_overlay.warp.coalescing-and-idle$' --repeat until-fail:3
ctest --test-dir out/s09-recovery/windows --output-on-failure -R '^(unit_startup_controller|unit_runtime_retirement|integration_host.(lifecycle|readiness|quarantine))$' --repeat until-fail:30
& out/s09-recovery/native/native_tuf_profile_test.exe --role-work
go test -count=1 -timeout=120s ./client/provisioner/... ./release/policy/... ./tests/security/release/tuf
go vet ./client/provisioner/... ./release/policy/... ./tests/security/release/tuf
Push-Location tests/integration/slice
go test -count=1 -v -timeout=180s ./...
Pop-Location
Push-Location tests/integration/service
go test -count=1 -timeout=120s -run '^(TestRoleHierarchyDeviceBindingAndLiveEntitlementRevocation|TestDeniedTargetReturnsNoArtifactBytesAfterRoleWithdrawal|TestProtectedReleaseStreamsVerifiedBytesWithoutCaching|TestEntitlementWithdrawalDuringSpoolStopsBeforeResponseStart|TestHTTPV2DefaultColdStartupFitsSixDeliveryUnits|TestDiscordBrowserLifecycleGoldens)$' -v .
Pop-Location
```

Run `build/ci/foundation/check-pe-hardening.ps1 -Directory` for `out/s09-recovery/windows/ship/bin`, `out/s09-recovery/native` and `out/s09-recovery/state`. Run `build/ci/foundation/run-foundation-checks.ps1` for `paths`, `deps` and `cmake-graph` with the strict product build and its generated `direct-links.dot`.
