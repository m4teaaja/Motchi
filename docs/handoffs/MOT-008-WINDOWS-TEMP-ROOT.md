# MOT-008 Windows staging test fixture handoff

## Scope and baseline

- Start SHA: `0bc917da1d830e5dd56392030767c3fc88f08dde`.
- Owned changes: `client/provisioner/http_v2_test.go`, `client/provisioner/stage_windows_security_test.go`, and this handoff.
- The composed V2 regression now passes a canonicalized, test-owned `t.TempDir()` to `NewFixture`, matching the Windows staging test helper's `filepath.EvalSymlinks` boundary.
- Failure output now checks `errors.As` before reading `Failure`; it reports stage, code, request counts, and the unwrapped cause only in test failure output. The temporary root is also shown only on failure.
- A Windows test creates an unused owned SUBST mapping, proves the alias and canonical path are the same file, requires strict pinning to reject the alias and accept the resolved path, and removes only the mapping it created. Cleanup is idempotent and can retry from `t.Cleanup` if explicit removal fails.

## Evidence

All checks ran on Windows with locked Go `1.27.4` (`go.exe` SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`) and `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`, `GOENV=off`.

- **PASS** — focused regression, 40 repetitions: `go test -count=40 -run '^(TestComposedV2ProvisionUsesSixDeliveryUnits|TestWindowsStageRootRejectsSubstAliasButAcceptsResolvedPath)$' ./client/provisioner`.
- **PASS** — `go vet ./...` in every module listed in `build/ci/foundation/go-modules.txt`.
- **PASS** — `go test -count=1 ./...` in every module listed in `build/ci/foundation/go-modules.txt`.
- **PASS** — `git diff --check`.
- **NOT_RUN** — hosted Windows CI rerun on this change; no claim is made about a rerun result.

## Finding and decision

Hosted Windows CI run #83 at prior SHA `7a8102f13fbcb08a68c0d0e4fa27abc818773b30` reported `CodeStaging=803` before download, five delivery units, and one `/v2/me` request. The actual temporary root and underlying cause were not recorded. A SUBST alias is a supported hypothesis for that failure because this test demonstrates the strict pin's alias rejection and canonical-path acceptance on the local Windows host. It is not a confirmed explanation of run #83.

The change is confined to test fixtures and diagnostics. Production `stage.go`, `stage_windows.go`, and `stage_linux.go` are unchanged; strict runtime path checks are preserved. No reference repository code or fixtures were used.

## Review, rollback, and next action

- Review the exact committed diff and run hosted Windows CI on the resulting SHA. If run #83 is reproduced, capture only the owned test root and unwrapped test cause in failure output to verify the hypothesis.
- Roll back atomically by reverting the feature commit; no schema, contract, or production behavior changes need migration.
- Push and merge were not performed. The authorized maintainer should integrate after independent review and green checks on the reviewed SHA.
