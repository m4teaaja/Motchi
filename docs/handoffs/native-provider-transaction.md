# Native provider transaction handoff

## Handoff correction

The first handoff draft listed machine-specific installation and workspace paths and described a Debug Ninja build as Release. Ninja is a single-configuration generator: `--config Release` does not select the build type. The original executable (`e9a7a40b32175ebbacafb273ddbff2b91ddc0c73697cdd352713064ae58d2b36`) was built as Debug and is superseded by the Release artifact and captured run below. No source code changed for this correction.

## Scope and disposition

- Assigned branch: `codex/native-provider-transaction`
- Approved starting SHA: `e3bb6a12d0476425fdfd0f7ba473c046af41867f`
- Original provider-to-persistence composition: **BLOCKED — contract**. [ADR-005’s 2026-12-04 V1 amendment](../architecture/decisions/ADR-005-release.md) explicitly says V1 does not import, migrate, dual-read, dual-write, or downgrade Go schema 3; [the V1 contract](../../contracts/artifact/standalone-qa-trust-state-v1.md) states that its `schema: 1` is independent of Go schema 3. `state::StateFromGoJson` returns its object unchanged (`tests/security/standalone/native_tuf/state/state.cpp`), while `codec::SerializeRecord` and `LoadState` validate the schema-1 persisted record (`tests/security/standalone/native_tuf/codec/codec.cpp`). No approved common adapter exists. No bridge or schema projection was retained.
- Completed fallback: one test-only V1 store expiry-boundary regression in `tests/security/standalone/native_tuf/transaction/transaction_test.cpp`. It proves ordinary `Load` accepts the existing populated V1 fixture one nanosecond before applicability expiry and does not change committed bytes. The adjacent existing assertion proves equality is `EXPIRED`.
- No production sources, shipping targets, contracts, schemas, gates, or provider activation changed. Source/license provenance: existing Motchi-owned V1 fixture and APIs; no imported source.

## Verification

Host toolchain matched the locked versions: CMake `3.31.6-msvc6`, Ninja `1.12.1`, MSVC `19.44.35230.0` / toolset `14.44.35207`, Windows SDK `10.0.26100.0`. The local nlohmann JSON archive matched pinned SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`; its existing source directory was read-only. FetchContent was fully disconnected. CMake was configured with `CMAKE_BUILD_TYPE=Release`, confirmed in `CMakeCache.txt`.

Configure and build commands, run from the Motchi worktree:

```powershell
cmake -S tests/security/standalone/native_tuf/transaction `
  -B out/native-tuf-transaction -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$env:MOTCHI_JSON_SOURCE" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build out/native-tuf-transaction --target native_tuf_transaction_test
out/native-tuf-transaction/native_tuf_transaction_test.exe
```

Run these commands from the locked Visual Studio 2022 x64 developer prompt. Set `$env:MOTCHI_JSON_SOURCE` to a local, read-only nlohmann/json 3.12.0 source directory whose archive digest matches the pin above. `CMAKE_BUILD_TYPE=Release` selects the Ninja configuration; the build command intentionally does not rely on `--config`.

Results:

- `out/native-tuf-transaction/native_tuf_transaction_test.exe` — **PASS**, exit 0, built as Release from commit `c007716f566c331b01e35d9558a6334c47b64a39`. Captured output is in `out/native-tuf-transaction/native_tuf_transaction_test.log`, SHA-256 `f3f17623c6c045602881dedc1df06d6efd4f62160a8728c93f36f993ea1a8242`. The log binds the source commit, `CMAKE_BUILD_TYPE=Release`, executable path, executable SHA-256 and exit code. It includes `PASS applicability expiry one nanosecond before boundary; committed bytes unchanged`; existing restart/load checks also passed.
- `ctest --test-dir out/native-tuf-transaction -C Release --output-on-failure` — no tests are registered with CTest; ran the built test executable directly.
- Existing symlink/reparse fixture — **BLOCKED** by host policy, as reported by the executable. It is not part of the new boundary assertion.
- `git diff --check` — **PASS**.
- Release executable SHA-256: `fd35d6bbf28998fedc34368f5bd7949f698d9c086872b3844b31147b97318805`.
- Changed source SHA-256 before commit: `a411ac675214720532b20a1afec7b67be125e32b7d08469609958c97ee64919`.

This is fixture-scoped store evidence only. NTFS namespace/power-loss durability, provider composition, production trust-state placement, and product startup remain unqualified or **NOT_RUN**. Rollback: revert the expiry-boundary assertion and its PASS line in `transaction_test.cpp`.

## Next action

Obtain independent review of the test-only diff. Keep the provider-to-V1 composition blocked unless the contract steward approves a separately reviewed contract change; do not infer schema migration authority from this regression.
