# MOT-008 PostgreSQL callback panic(nil) recovery

## Scope and revision

- **Package:** MOT-008, S07 Postgres callback panic recovery follow-up.
- **Baseline:** `082184515478a21251069b0ce24ffe813d0cbdf0`.
- **Branch:** `codex/mot-008-panicnil-recovery`.
- **Changed files:** `service/postgres_v2.go`, `tests/integration/service/postgres_durable_integration_test.go`, and this handoff.
- **PLAN:** unchanged; progress is for the plan steward to record.
- **Source provenance:** focused fix to existing Motchi-owned Postgres callback code and its durable integration test. No reference repository or external source was copied.

## Change

`UpdateV2` and `UpdateDiscord` now track whether their callback returned normally, independently of the value returned by `recover()`. Abnormal callback exit rolls back the SQL transaction, closes admission before attempting denial-journal preservation, preserves staged denials only in the journal, suppresses cleanup/preservation panics or errors, and re-panics the captured value. This detects `panic(nil)` with Go's `GODEBUG=panicnil=1`, where `recover()` returns nil.

The durable test relaunches its test binary with `GODEBUG=panicnil=1`. For both methods it stages a denial, panics with nil, verifies the panic is rethrown, verifies the staged event was not committed to `v2_audit_events`, verifies the denial is present in the independent journal, verifies admission remains closed, and restarts/reconciles before continuing.

## Validation

Toolchain and QA identities:

- Locked Go: `go1.27.4 windows/amd64`; `go.exe` SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`.
- Service test executable built from this worktree: SHA-256 `ab2aa13ee0d2e6829fa94987ad6ff00d1f51c47e35d4d0e879fe08f8a7af655f`.
- Disposable PostgreSQL QA engine: PostgreSQL 17.12; `postgres.exe` SHA-256 `009400781dbc21e147edaaffc0798d1815aa7dcc5ed58e3992bd7e5dc0893a1e`.
- Transcript: `%TEMP%\motchi-mot008-panicnil-validation-20261204.log` (outside the repository), SHA-256 `df6da3a39412dd7c0780867ce2fbe77d24c303562ad03927fd491a8e05dc62e6`.

Environment for Go commands: `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`, and `GOENV=off`.

| Classification | Check | Result and evidence |
|---|---|---|
| **PASS** | `go test -count=1 ./...` and `go vet ./...` in every module listed in `build/ci/foundation/go-modules.txt` (`.`, `service`, `tests/integration/service`, `tests/integration/slice`, `tests/security/service`). | Both commands passed in all five modules. Full output is in the external transcript above. |
| **PASS** | Fresh service CLI build: from `service`, `go build -o "$env:TEMP\motchi-mot008-panicnil-svc.exe" .\cmd\svc`. | Built with locked Go 1.27.4; executable hash recorded above. |
| **PASS** | From `tests/integration/service`, with `MOTCHI_PG_TEST_BIN` set to the verified PostgreSQL QA `bin` directory and `MOTCHI_SVC_TEST_EXE` set to the fresh service executable: `go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .`. | Test passed. It launches its child with `GODEBUG=panicnil=1`; the child exercised both `UpdateV2` and `UpdateDiscord`, checked no SQL commit, journal persistence, closed admission, panic propagation and restart reconciliation. Disposable clusters were fixture-managed. Transcript is external as above. |
| **PASS** | `git diff --check`. | Exit 0 before commit. |
| **NOT_RUN** | Deterministically queue a writer behind a protected-checkpoint failure and prove it cannot invoke a stale callback. | Existing exported seams do not expose deterministic mutex queue order. No timing assertion or production hook was introduced. |

The QA clusters were created and removed by the durable integration fixture. No persistent database, production environment, service configuration, contract or schema was changed. No product acceptance gate is claimed.

## Recovery and next action

Rollback is a single revert of this focused commit; there are no migrations or persistent schema changes. The independent reviewer should inspect the callback-exit marker, the panicnil child test and the exact durable assertions. The plan steward may then record MOT-008 progress. Do not treat the protected-checkpoint queued-writer race as passing; it remains **NOT_RUN** pending a reviewed deterministic seam or other valid synchronization observable.

**Publication:** not pushed; no PR prepared. This handoff is for local review and integration planning.
