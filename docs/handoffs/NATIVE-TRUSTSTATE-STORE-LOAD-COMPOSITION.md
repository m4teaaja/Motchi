# Native QA Trust-State V1 store-load composition

**Disposition:** `REVIEWED_PASS` for the V1 read-only fixture composition. This does not qualify a persistent writer or provider-level verifier/state transaction.

## Identity and scope

- Assigned start: `082887017104ea4f8710ce1485321914e603d5d4`.
- Source commit: `981f35cd97e0c9919d8928792b22275d1343c201`, independently reviewed against the assigned start.
- Integrated into `codex/integration-trial-s05-s08` by fast-forward at that commit. The later sibling Pipe V2 merge produced source candidate `7b81d715967b07348442a254301aae6ea27e3f65`; it did not alter the trust-state transaction files.
- Changed files: `tests/security/standalone/native_tuf/transaction/CMakeLists.txt` and `tests/security/standalone/native_tuf/transaction/transaction_test.cpp`.

The transaction target now runs the existing standalone QA V1 marker/record fixtures through the real disposable-directory `store::Load` and its codec validation callback. It checks typed failure category and phase, validation-hook counts, successful current-root `NormalOperations`, rejection of a decoded lagging-root `RotateRootOnly` record for ordinary load, and byte-for-byte unchanged committed files. Each fixture uses a newly created test-owned directory under the build tree. CTest's working directory is the isolated binary directory; fixture input paths remain absolute.

This change is read-only. It does not publish state, implement `Accept`/`AcceptApplicable`/`RotateRoot`, add a Go schema-3 to V1 bridge, change a contract/schema, or claim namespace durability or crash/power-loss resistance.

## Verification

Exact source commit `981f35cd97e0c9919d8928792b22275d1343c201`, Windows x64, pinned MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, and local nlohmann/json 3.12.0 source with `FETCHCONTENT_FULLY_DISCONNECTED=ON`.

- Focused `native_tuf_transaction_restart` CTest: **PASS (1/1)**.
- 21 additional store/codec fixture loads: 2 valid records, 8 invalid records, 9 invalid markers, lagging-root restriction, and current-root success; expected typed failures and committed bytes were checked.
- The existing ten restart cases passed in the same run.
- Reparse/symlink fixture: **BLOCKED** by the host policy. Namespace durability, crash atomicity, power-loss durability, and qualified `SUCCESS`: **NOT_RUN**.
- Independent exact-commit review: **REVIEWED_PASS**.

Evidence was captured at the exact source commit in the candidate worktree's ignored `out/native-trustload-parity-candidate-20261207/`:

| Artifact | SHA-256 |
| --- | --- |
| Configure/build/CTest output | `4ace8893c78a0d29804bde72922d23e8e4f6448bb1af49619b9cb5286416bb24` |
| CTest `LastTest.log` | `5064c8cd1f81ca64faca2fb3778d3f32fa726e4442a3236c4fd2ccf95f5271b1` |
| Test executable | `90cd21c503777a5a122051692b822c7d97ee2ea09a58e42836415bdba44cd63a` |

The test-owned disposable root was removed after the passing run. No other worktree was modified; no user state, QA credential/key store, or protected old HTTP-V2 testroot was accessed.

## Contract boundary and rollback

ADR-005 and the V1 trust-state contract still require provider, consumer, and independent acceptance before provider composition. V1 schema 1 remains independent from Go schema 3; no import, migration, dual-read/write, downgrade, or adapter was added. The existing codec/store publication path still cannot claim qualified durable success. Production trust placement, provider cutover, and shipping gates remain unchanged.

Rollback the source commit with a scoped `git revert 981f35cd97e0c9919d8928792b22275d1343c201`; retain the checkpoint and test evidence. No push or hosted CI run was made.
