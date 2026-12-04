# MOT-008 PostgreSQL callback panic(nil) recovery

## Scope and revision

- **Package:** MOT-008, S07 Postgres callback panic recovery follow-up.
- **Baseline:** `082184515478a21251069b0ce24ffe813d0cbdf0`.
- **Branch:** `codex/mot-008-panicnil-recovery`.
- **Changed files:** `service/postgres_v2.go`, `tests/integration/service/postgres_durable_integration_test.go`, and this handoff.
- **Task-specific lead assignment:** Correct the exact-SHA replay evidence in this MOT-008 handoff; docs-only authority for this filename was granted in the orchestration follow-up on 2026-12-04.
- **PLAN:** unchanged; progress is for the plan steward to record.
- **Source provenance:** focused fix to existing Motchi-owned Postgres callback code and its durable integration test. No reference repository or external source was copied.

## Change

`UpdateV2` and `UpdateDiscord` now track whether their callback returned normally, independently of the value returned by `recover()`. Abnormal callback exit rolls back the SQL transaction, closes admission before attempting denial-journal preservation, preserves staged denials only in the journal, suppresses cleanup/preservation panics or errors, and re-panics the captured value. This detects `panic(nil)` with Go's `GODEBUG=panicnil=1`, where `recover()` returns nil.

The durable test relaunches its test binary with `GODEBUG=panicnil=1`. For both methods it stages a denial, panics with nil, verifies the panic is rethrown, verifies the staged event was not committed to `v2_audit_events`, verifies the denial is present in the independent journal, verifies admission remains closed, and restarts/reconciles before continuing.

## Validation

The earlier local validation entries in this handoff are **superseded**. In particular, the previously recorded service test executable was built from a dirty worktree: its embedded VCS metadata identifies baseline `082184515478a21251069b0ce24ffe813d0cbdf0` and `vcs.modified=true`, so it is not evidence for the implementation SHA in this handoff. The earlier transcript does not expose the native integration test's output. Neither is used to support the PASS below, and no hash for that superseded executable is claimed here.

**PASS — independent exact-SHA replay by Sol.** The replay used reviewed implementation SHA `8c2bbd7f3a5d8183d86f23d88231213db2832884`. Its fresh service executable reports embedded `vcs.revision=8c2bbd7f3a5d8183d86f23d88231213db2832884` and `vcs.modified=false`; its SHA-256 is `6297dd99fd338faf0a61670a1d21dc95ea3b42063c64146420e5467af29136a3`. The replay environment was Go `go1.27.4 windows/amd64`, PostgreSQL `17.12`, Windows 11 x64, with `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`, and `GOENV=off`.

Sol ran the exact durable regression from `tests/integration/service` with `MOTCHI_PG_TEST_BIN` pointing to the disposable PostgreSQL 17.12 `bin` directory and `MOTCHI_SVC_TEST_EXE` pointing to the fresh executable:

```text
go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .
```

The parent test passed and its verbose output records that the child passed with `GODEBUG=panicnil=1`. The child exercises both `UpdateV2` and `UpdateDiscord`, verifies panic propagation, no primary audit-row commit before recovery, independent denial-journal persistence, closed admission, and restart reconciliation. The replay's sanitized external transcript is `%TEMP%\motchi-mot008-panicnil-sol-validation-8c2bbd7.log`, SHA-256 `b048df1c9a1afffc04f71e26bef4365d80d3182f2a36c9994040c4db9251d375`.

Sol also reports `go test -count=1 ./...` and `go vet ./...` passing in all five modules listed in `build/ci/foundation/go-modules.txt` (`.`, `service`, `tests/integration/service`, `tests/integration/slice`, `tests/security/service`). The external summary is `%TEMP%\motchi-mot008-panicnil-sol-all-modules-8c2bbd7.log`, SHA-256 `4e871c7a9727d52a532794bac330a1239566aa1b98f6122ebfb424dea4e8f74e`. These are Sol's exact-SHA replay records; the superseded local transcript is not their evidence.

| Classification | Check | Result |
|---|---|---|
| **PASS** | Sol's exact-SHA durable panic(nil) replay and five-module tests/vet above. | Passes are supported by the two sanitized, hash-identified external Sol logs and the clean-VCS fresh executable identity above. |
| **PASS** | `git diff --check` for this documentation correction. | Exit 0. |
| **NOT_RUN** | Deterministically queue a writer behind a protected-checkpoint failure and prove it cannot invoke a stale callback. | Existing exported seams do not expose deterministic mutex queue order. No timing assertion or production hook was introduced. |

The QA clusters were fixture-managed. No persistent database, production environment, service configuration, contract or schema was changed. No product acceptance gate is claimed.

## Recovery and next action

Rollback is a single revert of this focused commit; there are no migrations or persistent schema changes. The independent reviewer should inspect the callback-exit marker, the panicnil child test and the exact durable assertions. The plan steward may then record MOT-008 progress. Do not treat the protected-checkpoint queued-writer race as passing; it remains **NOT_RUN** pending a reviewed deterministic seam or other valid synchronization observable.

**Publication:** not pushed; no PR prepared. This handoff is for local review and integration planning.
