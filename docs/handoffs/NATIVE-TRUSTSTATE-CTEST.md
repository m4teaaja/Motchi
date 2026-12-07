# Native trust-state CTest discovery

## Scope and revision

- Approved starting SHA: `4d6752e722b7f7d757a0fc527868fd92f754b644`.
- Changed files: this handoff and `tests/security/standalone/native_tuf/transaction/CMakeLists.txt` only.
- No store, transaction test, schema, contract, toolchain lock, or product source changed.

The standalone transaction executable was already built by its CMake project but had no CTest registration. The CMake file now registers it as `native_tuf_transaction_restart` when `BUILD_TESTING` is enabled. CTest runs it from the repository root because the test creates temporary state under `current_path()/out/native-tuf-transaction/<PID>`; fixture input remains the compile-time absolute repository fixture path. The 120-second timeout bounds a suite whose child writer/reader waits are each capped at 10 seconds across ten restart cases. Labels are `security`, `native_tuf`, and `ds08`.

## Prior test evidence and limits

The transaction source at the approved start SHA is identical to source commit `c007716f566c331b01e35d9558a6334c47b64a39` (source blob `6c4d22daa56c06f189c32f2229484400d33fde1a`), whose captured Release executable exited 0. The evidence records executable SHA-256 `58efb603c2347815f9c1d79f91caf906aabb6ed976469a7040ee8fd36473cad1` and run-log SHA-256 `18ae9cb86dfe647b08eb6f7c7a9d53d6ffe3496534df5cda4394bb56405f01f8`. That run covered the pre-expiry boundary and existing restart/load checks; its reparse subfixture was **BLOCKED** by host policy. It ran the executable directly; CTest reported no registered tests. Separately, the DS-08 campaign handoff records 10 restart cases passing locally with independent review. This patch changes only discovery; it adds no test coverage and does not upgrade the prior qualification scope.

## Discovery evidence

Configured this source in `out/native-tuf-transaction-ctest` with the locked Windows toolchain, the already available nlohmann/json source, and `FETCHCONTENT_FULLY_DISCONNECTED=ON`. Resolved toolchain: CMake `3.31.6-msvc6`, Ninja `1.12.1`, MSVC `19.44.35230.0`, Windows SDK `10.0.26100.0`. From the locked VS 2022 x64 developer environment, the configuration arguments were:

```powershell
cmake -S tests/security/standalone/native_tuf/transaction `
  -B out/native-tuf-transaction-ctest -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$jsonSource" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
```

`$jsonSource` was the already-present source directory from the local DS-08 transaction build; no dependency download or build was performed. The pinned CMake installation's `ctest.exe --test-dir out/native-tuf-transaction-ctest -N` returned:

```text
Test #1: native_tuf_transaction_restart
Total Tests: 1
```

CTest also reported that `out/native-tuf-transaction-ctest/native_tuf_transaction_test.exe` is absent from this discovery-only build directory; this is expected because the test was not built or run. The result establishes registration only. Do not run the executable again solely for this registration change. Discovery is not a test execution or a new durability qualification.

## Status and next action

The scoped change is committed locally; no push was made. Keep provider composition, crash/power-loss durability, reparse fixture qualification, and production trust-state qualification at their existing statuses.
