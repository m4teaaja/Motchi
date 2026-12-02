# S06/S08 Windows standalone handoff

## Scope and commits

Branch: `codex/standalone-windows`, based on `6634a84d5f3b7515c3c0334a41d14f278566a0a6`.

- Runtime-only host readiness: `ecc8c48123ec0bbe8a49621932887d956cb69e8d`.
- Startup shell/helper integration: this handoff is committed with the second, separate QA shell/helper commit.

Reviewed S08 candidate source was `29cbd1f3aac3876de2b7016551154d0c213ca37f`. The implementation ports scoped behavior and tests into the assigned product paths; no reference repository or production environment was modified.

## Changes

The host runtime commit adds a fixed byte-layout readiness record, inherited pipe input/output, runtime readiness and failure reporting, and a pair-specific settings directory only when the exact startup-child switch and valid inherited context are present. Normal standalone startup continues using `MotchiStandaloneDev`. The host owns the matching wire record and does not depend on `startup.shell`.

The QA shell/helper commit adds the Windows helper executable and protected enrollment/credential interfaces, fixed helper image identity generation, authenticated inherited helper pairing, the native startup UI/controller, exact-image staging/pinning and suspended runtime launch, cancellation/retry/exit handling, and scoped startup tests/build registration. The startup helper/auth path remains unavailable without an independently enrolled QA config. The signed runtime fixture used below is service-ineligible and only supports local launch qualification.

## Verification

All commands were run in the pinned Windows MSVC/Ninja build with the locked Go toolchain.

| Check | Result | Evidence |
| --- | --- | --- |
| Build `motchi_standalone`, `motchi_standalone_startup`, `startup_helper_pair_smoke`, `startup_signed_runtime_smoke`, `unit_startup_controller`, `visual_startup_window` | PASS | `cmake --build out/build/windows-msvc-debug --target motchi_standalone motchi_standalone_startup startup_helper_pair_smoke startup_signed_runtime_smoke unit_startup_controller visual_startup_window` |
| Startup controller and visual UI tests | PASS, 2/2 | `ctest.exe --test-dir out/build/windows-msvc-debug --output-on-failure -R 'unit_startup_controller|visual_startup_window'` |
| Local helper inherited-pipe pairing smoke | PASS, exit 0 | `test/bin/startup_helper_pair_smoke.exe`; completed with authenticated pair identity and expected protocol sequence |
| Go provisioner tests | PASS | `$env:GOTOOLCHAIN='local'; out/tools/go-extract/go/bin/go.exe test ./client/provisioner` |
| Exact-image runtime launch/readiness | PASS | Disposable TUF-verified target `2d16c90fd03532ee91d5b301e77af80416f65f5b904c1a885364ed45cfb36854`, 3,071,488 bytes; root digest `67fcefd92e43b713a7129b985187251feb5f88106ad397ad8d177d7683742bce`; service-ineligible smoke fixture. Runtime readiness was observed, the runtime exited with code 0, and no child process remained. |
| Staging/image/pair cleanup | PASS | Image and ancestor replacement attempts were refused while pinned; staging/session directories and pair-specific QA settings were absent after exit. The earlier stale run's NVIDIA cache residue was left untouched. |
| Startup shell UI smoke | PASS for local UI/close path | Startup displayed its no-connection recoverable error; Continue without Motchi closed the owned shell/helper. No browser, service, game, or authentication action occurred. |
| Go helper PE CFG/CET hardening | FAIL | Exact scanner output: `FAIL motchi_provisioner.exe: missing Control Flow Guard; CET shadow stack compat`. The companion scan reported 3 images and 1 failure. The runtime and startup-shell images passed ASLR, HEASLR, DEP, CFG, CET, and static-CRT checks. |
| S07 service callback, Discord auth, integrated CI/Q01/Q12, Dev eligibility | NOT_RUN | No qualified service TLS origin/CA or callback route was available; this artifact is test-scoped and service-ineligible. |

The pinned Go linker in `src/cmd/link/internal/ld/pe.go` emits only `SECURITY_COOKIE_UNUSED` in its PE load config. The required CFG instrumentation is compiler-side; adding a linker decoration does not qualify the helper. The hardening gate was not waived or reclassified.

## Security and lifecycle decisions

- Runtime launch is allowed only from the fixed owned standalone path after independently verified exact bytes, pinned no-write/no-delete image handle, protected non-reparse staging ancestry, and a bounded pre-resume identity check. The child is created suspended and owned cleanup retires its process/job/lease.
- Paired runtime settings are isolated under the pair ID in the QA subtree. The pre-existing regular standalone settings directory was not read or modified by paired smoke.
- Credentials, tokens, service configuration, and signing keys were not added to source. No qualified enrollment config was supplied, so service authentication remains disabled.
- The disposable TUF root and signed target are strictly local smoke inputs. They make no CI, Q01/Q12, Dev, or production eligibility claim.

## Rollback and next action

Revert the two commits independently in reverse order. Keep the Go helper hardening failure visible and block shipping/Dev promotion until a supported toolchain produces a helper satisfying CFG and CET checks. Resume service-backed enrollment only after durable-service supplies a qualified TLS identity and registered QA values; then regenerate exact-byte release evidence and rerun the applicable CI and quality gates on the reviewed combined SHA.

## Follow-up: Started ownership and retirement

The paired helper now binds custody to the actual Pipe V2 transfer generation that consumed the offer (the first SELECT transfer is generation 2 after generation 1 authentication). The exact Ready nonce and deadline remain correlated, and Pipe V2 wire bytes are unchanged. Only a valid correlated STARTED relinquishes helper staging custody; the helper then exits successfully. A native per-profile event is inherited by the fixed helper and held by the supervisor through runtime lifetime, so helper lease release cannot release the supervisor's lease.

After the exact runtime child exits, native cleanup retires only `runtime.part`, its digest directory, and that pair's QA settings. Staged image and digest-directory deletion reopen the fixed names with DELETE access, compare saved volume/file IDs, type, link count and final path, then mark the verified handles for deletion. Start rejection and pre-relinquishment termination remove pair settings only after child exit is confirmed; staged-image cleanup stays with helper custody in that case. The directory-attribute predicate now admits only ordinary directories, and path construction in `noexcept` cleanup paths is caught.

| Follow-up check | Result | Evidence |
| --- | --- | --- |
| Focused native build | PASS | Pinned VS BuildTools CMake/Ninja build of `unit_runtime_retirement` |
| Joined STARTED generation/custody regression | PASS | `go.exe test ./client/provisioner -run 'TestPipeV2StartedUsesConsumedGenerationAndTransfersStageCleanup|TestInheritedProfileLeaseDoesNotReleaseSupervisorEvent' -count=1`; the first test exercises auth generation 1, consumed SELECT/STARTED generation 2, helper relinquishment, and supervisor retirement of the exact staged file/digest directory |
| Native staged-image and paired-settings retirement regression | PASS, 1 case / 20 checks | `out/build/windows-msvc-debug/test/bin/unit_runtime_retirement.exe`; confirms file and digest directory removal, pair settings removal, and preservation of the staging root and neighboring settings directory |
| Whitespace/error check | PASS | `git diff --check` |
| Interactive enrolled runtime on the follow-up source | NOT_RUN | No foreground slot was reserved; prior exact-image smoke did not exercise the enrolled helper STARTED handoff fixed here. A fresh signed artifact and reserved QA slot are required for that qualification. |
| Go helper PE CFG/CET | FAIL | Still reports `FAIL motchi_provisioner.exe: missing Control Flow Guard; CET shadow stack compat`; this follow-up does not waive or hide the hardening gate. |
