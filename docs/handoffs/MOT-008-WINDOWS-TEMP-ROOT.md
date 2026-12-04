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
- **PASS** — hosted Windows Go job, exact candidate test tree; run [#84](https://github.com/m4teaaja/Motchi/actions/runs/47257625672) on `9fc47384ea4d795e3b2ea4aa49e28ef1e257ef9b`, including the formerly failing composed V2 regression.
- **FAIL** — same exact run: `windows-native` passed 91/92 CTests; only `foundation_pe_hardening` rejected `motchi_provisioner.exe` for missing genuine CFG instrumentation and CET compatibility. All remaining CI jobs passed; `ci-gate` failed on this required hardening check.

## Finding and decision

Hosted Windows CI run #83 at prior SHA `7a8102f13fbcb08a68c0d0e4fa27abc818773b30` reported `CodeStaging=803` before download, five delivery units, and one `/v2/me` request. The actual temporary root and underlying cause were not recorded. A SUBST alias is a supported hypothesis for that failure because this test demonstrates the strict pin's alias rejection and canonical-path acceptance on the local Windows host. It is not a confirmed explanation of run #83.

The change is confined to test fixtures and diagnostics. Production `stage.go`, `stage_windows.go`, and `stage_linux.go` are unchanged; strict runtime path checks are preserved. No reference repository code or fixtures were used.

## Review, rollback, and next action

- Sol returned **REWORK** on the first fixture commit: drive-letter selection could mistake a dangling DOS-device mapping for an unused letter, and `subst /d` cleanup did not bind removal to the test-owned target. Follow-up commit `0ebe5e9105f8de68be0c4b20f153201770780956` replaces that cleanup with QueryDosDeviceW/DefineDosDeviceW identity checks and exact-match removal. Sol independently reviewed the corrected code **PASS**; 40 repeated focused runs had zero skips/failures. The correction remains test-only. Run #84 confirms the composed staging regression and Windows Go job pass, but its package-level logs do not prove that the skippable SUBST subtest executed. Run #83's root/cause remain unconfirmed.
- Roll back atomically by reverting candidate test commit `c97b51a44918ed7da86105ea63b8964fda05646b`; no schema, contract, or production behavior changes need migration.
- The feature branch itself was not pushed. The reviewed test commit is present on the pushed combined candidate branch; no PR was merged. The candidate still fails the independent CFG/CET gate.
