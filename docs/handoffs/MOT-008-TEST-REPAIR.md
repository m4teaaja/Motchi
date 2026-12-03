# MOT-008 GuardV2 integration regression follow-up

**Baseline:** `04bcebd3cfd08ab3d08eb07b64426d8c780edddd`
**Branch:** `codex/mot-008-guardv2-lock-testfix`
**Scope:** Test harness only. No production code, contract, policy, budget or shared plan was changed.

## Change

The PostgreSQL integration helper `assertExclusiveV2UpdateProgresses` previously returned an intentional callback error from `UpdateV2`. That error takes the denial-preservation path, which correctly closes store admission in this fixture; therefore the following `GuardV2` callback was never reached. The helper now returns nil and requires the exclusive update callback to run and commit. This preserves an admitted store for both the GuardV2 callback-error and callback-panic paths.

Source provenance: an independently authored correction to the existing Motchi integration test. No reference repository or external source was copied.

## Acceptance results

| Classification | Requirement | Evidence |
|---|---|---|
| **PASS** | Callback-error and callback-panic GuardV2 exits release the shared PostgreSQL session lock; a subsequent exclusive UpdateV2 progresses without test-induced admission closure. | The durable integration case ran against PostgreSQL 17.12. It probed lock release through a separate admin pool and verified both exclusive-update callbacks committed. |
| **NOT_RUN** | Deterministically queue GuardV2 behind an UpdateV2 whose protected checkpoint advance fails, then prove no stale callback/authorization. | Existing exported seams do not expose a deterministic signal that a GuardV2 waiter is queued behind the Go admission mutex. A start-channel or delay would not establish queue order and would introduce timing dependence; adding a production hook is outside this test-only scope. No synthetic failure case was claimed. |
| **PASS** | Exact durable PostgreSQL integration run with Go 1.27.4 and PostgreSQL 17.12. | `go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .` passed. The test itself reports its unrelated service-process subcheck **NOT_RUN** because `MOTCHI_SVC_TEST_EXE` was unset. |
| **PASS** | `git diff --check` | Exit code 0. |

The Go executable SHA-256 was `8328D44E29AAFB5779E4424C639FA18CBD0A437CF71FAA0B0F1CCC7B2C6FB98C`; PostgreSQL `postgres.exe` SHA-256 was `009400781DBC21E147EDAAFFC0798D1815AA7DCC5ED58E3992BD7E5DC0893A1E`. PostgreSQL reported version 17.12 and Go reported `go1.27.4 windows/amd64`.

## Limitations and recovery

The test's existing subprocess service startup/health/shutdown subcheck was **NOT_RUN** because `MOTCHI_SVC_TEST_EXE` was not supplied. The deterministic protected-checkpoint failure race remains **NOT_RUN**, not PASS. No persistent database or external state was modified; PostgreSQL test clusters were temporary. Rollback by reverting the focused test/handoff commit.

**Next action:** independent review of the test-only diff. A deterministic checkpoint failure race requires a test seam or synchronization observable beyond the existing exported interface; submit that as a separately reviewed proposal if still required.
