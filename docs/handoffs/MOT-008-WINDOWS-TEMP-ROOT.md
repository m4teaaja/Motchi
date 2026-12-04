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

## Exact DOS-device cleanup follow-up

- Follow-up start SHA: `9fc47384ea4d795e3b2ea4aa49e28ef1e257ef9b`.
- The Windows fixture now checks each candidate drive with `QueryDosDeviceW` before choosing it. A dangling DOS-device mapping counts as occupied even when `os.Stat` would report the drive root missing. It creates the test alias with `DefineDosDeviceW`, records the exact raw target, and removes with `DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE | DDD_RAW_TARGET_PATH`.
- Cleanup treats an already-absent target as clean, queries before and after removal, and remains safe to call from both explicit cleanup and `t.Cleanup`. A later mapping under the same drive name is preserved. `TestRemoveOwnedDosDevicePreservesReusedLetter` simulates cleanup, drive-letter replacement, and repeated cleanup; it passes and verifies the replacement was not removed.
- The alias remains the current namespace mapping on both sides of the alias pin rejection; the fixture checks QueryDosDeviceW's first returned target, which is the current mapping. The regression checks the stable canonical-path failure fragment `staging directory resolved unexpectedly`, then verifies the resolved owned path still pins successfully. `os.SameFile` continues to prove the alias and canonical path identify the same directory.
- API behavior follows Microsoft's [DefineDosDeviceW documentation](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-definedosdevicew) and [QueryDosDeviceW documentation](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-querydosdevicew). No product staging code or dependencies changed.

All local checks below used locked Go `1.27.4 windows/amd64`, executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`, with `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`, and `GOENV=off`:

- **PASS** — `go test -count=40 -v -run '^(TestComposedV2ProvisionUsesSixDeliveryUnits|TestWindowsStageRootRejectsSubstAliasButAcceptsResolvedPath)$' ./client/provisioner`. Verbose output shows the Windows alias test executed and passed all 40 times, with no skip. Ignored local transcript `out/mot008-subst-cleanup-rework/focused-40-verbose.log`, SHA-256 `d0bff549c59f1095107bd568fabdb5969d3ba4831783b63094b263b7d5969178`.
- **PASS** — `go test -count=1 -run '^TestRemoveOwnedDosDevicePreservesReusedLetter$' ./client/provisioner`.
- **PASS** — `go vet ./...` and `go test -count=1 ./...` in each allowed module from `build/ci/foundation/go-modules.txt`: `.`, `service`, `tests/integration/service`, `tests/integration/slice`, and `tests/security/service`.
- **PASS** — `go run ./build/ci/foundation/foundationcheck paths -root .`: 945 inputs, 0 violations, 0 reviewed exceptions.
- **PASS** — `git diff --check`.

Hosted evidence is distinct from the local run. Exact-SHA Actions run [#84](https://github.com/m4teaaja/Motchi/actions/runs/47257625672), run ID `47257625672`, used head `9fc47384ea4d795e3b2ea4aa49e28ef1e257ef9b`. Its `go-test (windows-latest)` job passed, but that job's summary does not establish that the skippable SUBST alias test executed. The full native logs for both #83 and #84 report that `motchi_provisioner.exe` is missing Control Flow Guard and CET shadow-stack compatibility; #84's `foundation_pe_hardening` assertion directly confirms both. The required `ci-gate` therefore remains failed. Earlier run #83's `CodeStaging=803` root and cause remain unconfirmed. This test-only change does not claim either hosted run was repaired.

The focused test file SHA-256 after this follow-up is `cf17122b1d8c4cf877ec16b032ef1a8fba4ca3e2f4f38fcbc754f05f9d76e25a`.

## Finding and decision

Hosted Windows CI run #83 at prior SHA `7a8102f13fbcb08a68c0d0e4fa27abc818773b30` reported `CodeStaging=803` before download, five delivery units, and one `/v2/me` request. The actual temporary root and underlying cause were not recorded. A SUBST alias is a supported hypothesis for that failure because this test demonstrates the strict pin's alias rejection and canonical-path acceptance on the local Windows host. It is not a confirmed explanation of run #83.

The change is confined to test fixtures and diagnostics. Production `stage.go`, `stage_windows.go`, and `stage_linux.go` are unchanged; strict runtime path checks are preserved. No reference repository code or fixtures were used.

## Review, rollback, and next action

- Sol returned **REWORK** on the first fixture commit: drive-letter selection could mistake a dangling DOS-device mapping for an unused letter, and `subst /d` cleanup did not bind removal to the test-owned target. Follow-up commit `0ebe5e9105f8de68be0c4b20f153201770780956` replaces that cleanup with QueryDosDeviceW/DefineDosDeviceW identity checks and exact-match removal. Sol independently reviewed the corrected code **PASS**; 40 repeated focused runs had zero skips/failures. The correction remains test-only. Run #84 confirms the composed staging regression and Windows Go job pass, but its package-level logs do not prove that the skippable SUBST subtest executed. Run #83's root/cause remain unconfirmed.
- Roll back the staging fixture by reverting the cleanup correction `a13a3274252cc9ddcbd230098cb7f4881fb592bd` and then the original fixture commit `c97b51a44918ed7da86105ea63b8964fda05646b`; no schema, contract, or production behavior changes need migration.
- The feature branch itself was not pushed. The reviewed test commit is present on the pushed combined candidate branch; no PR was merged. The candidate still fails the independent CFG/CET gate.
