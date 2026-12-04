# MOT-008 GuardV2 integration regression follow-up

**Baseline:** `04bcebd3cfd08ab3d08eb07b64426d8c780edddd`
**Branch:** `codex/mot-008-guardv2-lock`
**Scope:** Test harness only. No production code, contract, policy, budget or shared plan was changed.

## Change

The PostgreSQL integration helper `assertExclusiveV2UpdateProgresses` previously returned an intentional callback error from `UpdateV2`. That error takes the denial-preservation path, which correctly closes store admission in this fixture; therefore the following `GuardV2` callback was never reached. The helper now returns nil and requires the exclusive update callback to run and commit. This preserves an admitted store for both the GuardV2 callback-error and callback-panic paths.

Source provenance: an independently authored correction to the existing Motchi integration test. No reference repository or external source was copied.

## Acceptance results

| Classification | Requirement | Evidence |
|---|---|---|
| **PASS** | Callback-error and callback-panic GuardV2 exits release the shared PostgreSQL session lock; a subsequent exclusive UpdateV2 progresses without test-induced admission closure. | The durable integration case ran against PostgreSQL 17.12. It probed lock release through a separate admin pool and verified both exclusive-update callbacks committed. |
| **NOT_RUN** | Deterministically queue GuardV2 behind an UpdateV2 whose protected checkpoint advance fails, then prove no stale callback/authorization. | Existing exported seams do not expose a deterministic signal that a GuardV2 waiter is queued behind the Go admission mutex. A start-channel or delay would not establish queue order and would introduce timing dependence; adding a production hook is outside this test-only scope. No synthetic failure case was claimed. |
| **PASS** | Exact durable PostgreSQL integration run, including `svc serve` startup/health/shutdown and post-shutdown recovery, with Go 1.27.4 and PostgreSQL 17.12. | From `tests/integration/service`, `go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .` passed with `MOTCHI_SVC_TEST_EXE` set to the freshly built service executable. The integration test created disposable PostgreSQL clusters and test configuration, observed readiness, clean shutdown and durable recovery. |
| **PASS** | `git diff --check` | Exit code 0. |

The Go executable SHA-256 was `8328D44E29AAFB5779E4424C639FA18CBD0A437CF71FAA0B0F1CCC7B2C6FB98C`; PostgreSQL `postgres.exe` SHA-256 was `009400781DBC21E147EDAAFFC0798D1815AA7DCC5ED58E3992BD7E5DC0893A1E`; service executable SHA-256 was `DDF7E68BCA5D00A6B7944B1DEF51F791D67BD16BBF10D8F7C1BB10DD8BB2FD95`. The retained ignored test transcript `out/mot008-pg-subprocess.log` has SHA-256 `2D9E1FFF1E6B2D7663E442637915B6C272158FFE789F5BC172B99A89E8C34662`. PostgreSQL reported version 17.12 and Go reported `go1.27.4 windows/amd64`.

## Limitations and recovery

The deterministic protected-checkpoint failure race remains **NOT_RUN**, not PASS; current exported seams do not provide deterministic waiter-queue observation. No persistent database or external state was modified; PostgreSQL test clusters and service settings were temporary. Rollback by reverting the focused test/handoff commit and this evidence update.

**Next action:** independent review of the test-only diff. A deterministic checkpoint failure race requires a test seam or synchronization observable beyond the existing exported interface; submit that as a separately reviewed proposal if still required.

## Combined-candidate re-run · 2026-12-04

**Candidate source:** `3bfe07cfa5dcbf191d1a0c27f2e3abb0c3becc4a` (the service sources are unchanged by later candidate documentation updates).

The previously missed approved QA package was located in the existing `feature-SVC-01-03-service` worktree. Its `postgres.exe` reports PostgreSQL 17.12 and matches the recorded SHA-256 `009400781dbc21e147edaaffc0798d1815aa7dcc5ed58e3992bd7e5dc0893a1e`.

Built the candidate's `service/cmd/svc` with pinned Go 1.27.4 and ran from `tests/integration/service`:

```powershell
$env:MOTCHI_PG_TEST_BIN = '<verified PostgreSQL 17.12 QA bin directory>'
$env:MOTCHI_SVC_TEST_EXE = '<candidate out directory>/candidate-motchi-svc.exe'
go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .
```

**PASS:** the test created isolated disposable primary and checkpoint clusters, exercised durable migration/privilege and GuardV2 lock-release assertions, started `svc serve`, observed health and clean shutdown, then reopened durable state. The test process exited 0 in 7.486 seconds. Fresh service executable SHA-256: `2cd8b7c4095d82b78d740427ab4575f72d0997c03f709f2e1ea9c7f18681851c`. Captured ignored transcript `out/candidate-mot008-pg-subprocess.log` SHA-256: `73324d2889433086638eaa47ff718cd81137fb28a4649792ccfbd5364357ab58`. The harness uses temporary clusters and test configuration; no persistent database or service configuration was modified.

This rerun does not close the deterministic protected-checkpoint queued failure race; it remains **NOT_RUN**. No source, schema, owner decision, or acceptance gate changed.

## Callback panic denial preservation · 2026-12-04

**Baseline:** `9fc47384ea4d795e3b2ea4aa49e28ef1e257ef9b`
**Branch:** `codex/mot-008-postgres-panic-denial-fix`

`UpdateV2` and `UpdateDiscord` now roll back on a callback panic, close admission before attempting denial preservation, preserve staged denial records in the independent journal, and rethrow the original panic. Preservation errors or panics cannot reopen admission or replace the callback panic. The durable PostgreSQL regression stages a valid denial, panics, recovers the original panic, verifies the exact journal event and closed admission, then restarts and reconciles before exercising the next callback path.

| Classification | Result | Evidence |
|---|---|---|
| **IMPLEMENTED / PASS** | Code and deterministic durable regression for `UpdateV2` and `UpdateDiscord` panic-after-denial behavior. | Each panic was rethrown unchanged; the staged audit appeared in the expected journal; later admission was rejected; journal recovery reconciled on restart. |
| **PASS** | Service tests and vet with pinned Go 1.27.4. | `go test -count=1 ./...` and `go vet ./...` from `service`; Go executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`. |
| **PASS** | Durable PostgreSQL integration against disposable PostgreSQL 17.12 clusters, including fresh `svc serve` health/shutdown and recovery. | `go test -count=1 -run '^TestDurableV2PostgresRestartRecoveryAndPrimaryOnlyRestore$' -v .` from `tests/integration/service`; `postgres.exe` SHA-256 `009400781dbc21e147edaaffc0798d1815aa7dcc5ed58e3992bd7e5dc0893a1e`; service executable SHA-256 `ff94a500265e8374c99f7737eb7d72427d9e4114a963b5bbc1095ec4bf6216f6`; captured log SHA-256 `2f1e7635202c86460ef005b9b275c486eeb4fad599ae2e29f16be5b62a9d3afa`. The test exited 0 in 7.457 seconds. Evidence files were kept outside the workspace under the local Temp directory. No PostgreSQL test process remained after completion. |
| **PASS** | Foundation path scan and `git diff --check`. | `go run ./build/ci/foundation/foundationcheck paths -root .`: 945 inputs, 0 violations, 0 reviewed exceptions. `git diff --check`: exit 0. |
| **NOT_RUN** | Deterministically queue a writer behind a protected-checkpoint failure and prove stale callback/authorization does not run. | Existing exported seams do not expose deterministic mutex queue order; no timing-based assertion or production hook was added. |

**Product acceptance:** not claimed; these scoped code/test results do not advance a product gate. The disposable PostgreSQL test clusters were stopped by fixture cleanup, and a process check found no remaining `postgres.exe` instance. Rollback by reverting the focused service, integration-test, and handoff changes.
