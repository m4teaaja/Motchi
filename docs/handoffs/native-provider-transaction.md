# Native provider transaction handoff

## Scope and disposition

- Assigned branch: `codex/native-provider-transaction`
- Approved starting SHA: `e3bb6a12d0476425fdfd0f7ba473c046af41867f`
- Original provider-to-persistence composition: **BLOCKED — contract**. [ADR-005’s 2026-12-04 V1 amendment](../architecture/decisions/ADR-005-release.md) explicitly says V1 does not import, migrate, dual-read, dual-write, or downgrade Go schema 3; [the V1 contract](../../contracts/artifact/standalone-qa-trust-state-v1.md) states that its `schema: 1` is independent of Go schema 3. `state::StateFromGoJson` returns its object unchanged (`tests/security/standalone/native_tuf/state/state.cpp`), while `codec::SerializeRecord` and `LoadState` validate the schema-1 persisted record (`tests/security/standalone/native_tuf/codec/codec.cpp`). No approved common adapter exists. No bridge or schema projection was retained.
- Completed fallback: one test-only V1 store expiry-boundary regression in `tests/security/standalone/native_tuf/transaction/transaction_test.cpp`. It proves ordinary `Load` accepts the existing populated V1 fixture one nanosecond before applicability expiry and does not change committed bytes. The adjacent existing assertion proves equality is `EXPIRED`.
- No production sources, shipping targets, contracts, schemas, gates, or provider activation changed. Source/license provenance: existing Motchi-owned V1 fixture and APIs; no imported source.

## Verification

Host toolchain matched the locked versions: CMake `3.31.6-msvc6`, Ninja `1.12.1`, MSVC `19.44.35230.0` / toolset `14.44.35207`, Windows SDK `10.0.26100.0`. The local nlohmann JSON archive matched pinned SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`; it was read from the existing `integration-trial-s05-s08` worktree and not modified. FetchContent was fully disconnected.

Configure and build commands, run from the Motchi worktree:

```powershell
cmd.exe /d /s /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 && "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -S tests/security/standalone/native_tuf/transaction -B out/native-tuf-transaction -G Ninja -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="C:\Users\mateaaja\Documents\Motchi-worktrees\integration-trial-s05-s08\out\deps\json" -DFETCHCONTENT_FULLY_DISCONNECTED=ON'
cmd.exe /d /s /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 && "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build out/native-tuf-transaction --config Release --target native_tuf_transaction_test'
```

Results:

- `out/native-tuf-transaction/native_tuf_transaction_test.exe` — **PASS**, exit 0. Output includes `PASS applicability expiry one nanosecond before boundary; committed bytes unchanged`; existing restart/load checks also passed.
- `ctest --test-dir out/native-tuf-transaction -C Release --output-on-failure` — no tests are registered with CTest; ran the built test executable directly.
- Existing symlink/reparse fixture — **BLOCKED** by host policy, as reported by the executable. It is not part of the new boundary assertion.
- `git diff --check` — **PASS**.
- Executable SHA-256: `e9a7a40b32175ebbacafb273ddbff2b91ddc0c73697cdd352713064ae58d2b36`.
- Changed source SHA-256 before commit: `a411ac675214720532b20a1afec7b67be125e32b7d08469609958c97ee64919`.

This is fixture-scoped store evidence only. NTFS namespace/power-loss durability, provider composition, production trust-state placement, and product startup remain unqualified or **NOT_RUN**. Rollback: revert the expiry-boundary assertion and its PASS line in `transaction_test.cpp`.

## Next action

Obtain independent review of the test-only diff. Keep the provider-to-V1 composition blocked unless the contract steward approves a separately reviewed contract change; do not infer schema migration authority from this regression.
