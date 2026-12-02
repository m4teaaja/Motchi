# S02 standalone WARP idle regression closure

**2026-12-02 · Europe/Berlin** · baseline `1f00da7bd2ef263f637707efa95d54560cc3c054` · branch `feature/S02-idle-regression-closure`

## Finding

The intermittent wake came from event delivery. `OverlayWindow::setTracking` installed a process-wide out-of-context WinEvent hook covering foreground and minimize events. Windows delivered those unrelated events to the render thread's message queue; `MsgWaitForMultipleObjectsEx` returned, incrementing `wakeups`, while no frame was due. At the recovery baseline, WARP run 5 of 10 failed the strict settled-idle assertion with **2 wakes, 0 renders, 0 presents** (runs 1–4 passed). That evidence excludes an unintended scheduled frame; no lifecycle transition is required to produce it. The product already receives focus/minimize facts through the host surface snapshot, and the owned overlay window follows its owner.

The fix removes the system-wide hook and keeps target-process location and destruction hooks. Hook registration/retirement now handles partial registration and retries failed unhooks without leaving a live callback route. Idle acceptance remains strict: the existing 1-second assertion still requires no change in renders, presents or total wakes. Wait-return counters distinguish scheduler handles, DXGI handles and message-queue wakes.

## Selected S02 work reused

From investigation `c4228cabaec5bf135a6f8a066aab857b3cced87f`, selectively reused the diagnosis/removal of the global foreground hook, split wait accounting, and the design for an unrelated foreground transition test. No branch merge or unrelated S02/S09 changes were taken. The new test uses two owned probe processes, labels the case `foreground`, and checks that confirmed unrelated foreground changes produce no renderer wakes or frames. It reports BLOCKED when Windows denies foreground activation.

## Changed files

- `client/runtime/overlay/include/motchi/overlay/overlay.h`
- `client/runtime/overlay/include/motchi/overlay/detail/wait_accounting.h` (new)
- `client/runtime/overlay/include/motchi/overlay/overlay_window.h`
- `client/runtime/overlay/src/overlay.cpp`
- `client/runtime/overlay/src/overlay_window.cpp`
- `tests/integration/gfx/CMakeLists.txt`
- `tests/integration/gfx/test_overlay.cpp`
- `docs/handoffs/S02.md`
- `docs/quality/runs/standalone/S02-IDLE-REGRESSION-CLOSURE.md`

No reference repository files, game components, shared contracts, production settings or release policy were changed.

## Verification

Windows 11 x64 build 26100; locked toolchain identity matches `build/toolchains/toolchain-lock.json`: MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4. CMake configuration and full build passed.

Test image `out/s02-idle-closure/windows/test/bin/integration_overlay.exe`, SHA-256 `ae924b991415cb7b8ebe3990c143e13bd0154ddd162976303af693ce7c2c90a2`. The strict toolchain lock identity is `052996f00b40a2b81dc0e7b47e3875f92566a59dc251a7309a81c9ae274dbad1`.

| Classification | Command / result |
| --- | --- |
| **FAIL (baseline reproduced)** | `ctest --test-dir out/s02-idle-closure/windows --output-on-failure -R '^integration_overlay\.warp\.coalescing-and-idle$' --repeat until-fail:10` — 4 PASS, run 5 FAIL, 2 wakes and no render/present; CTest stopped at first failure. |
| **PASS** | Same focused WARP case after fix, `--repeat until-fail:30` — 30/30 PASS; each settled interval had 0 wakes. |
| **PASS** | `integration_overlay.warp.wait-accounting` in nonforeground suite — split accounting assertions passed. |
| **BLOCKED** | `integration_overlay.warp.idle-ignores-unrelated-foreground` — Windows denied foreground activation to the CTest process, so the real transition could not be exercised. It is labeled `foreground` and excluded from nonforeground CTest. |
| **FAIL (out of assignment)** | `ctest --test-dir out/s02-idle-closure/windows --output-on-failure -LE 'gpu-hw|foreground'` in the locked developer prompt — 85/86 PASS; `foundation_pe_hardening` reports `motchi_provisioner.exe` missing CFG and CET shadow-stack compatibility. The deliberate rejected-fixture test passes. This is the known S09 helper failure and remains visible. |

The same nonforeground suite was first run outside the Visual Studio developer prompt; both PE-hardening tests then failed because `dumpbin.exe` was unavailable. The recorded 85/86 result is the rerun in the correct prompt. Hardware-adapter and interactive foreground lanes are **NOT_RUN/BLOCKED** respectively. Pinned Gitleaks 8.30.1 reported no leaks across all changed paths.

Hosted [CI run 46982526191](https://github.com/m4teaaja/Motchi/actions/runs/46982526191) on source commit `741320eace943efcc21040b9bb466db5a2252279` completed with 7/8 jobs passing. The Windows job built successfully and passed CTest except the same `foundation_pe_hardening` failure for `motchi_provisioner.exe` missing Control Flow Guard and CET shadow-stack compatibility. The rejected-fixture hardening test passed. WARP `coalescing-and-idle` passed in hosted CTest. No unrelated run was used as evidence.

## Plan, rollback and handoff

Proposed PLAN progress: S02 idle regression closure PASS for the standalone WARP lane; foreground lane BLOCKED by desktop activation policy; retain the unrelated helper hardening failure. PLAN itself is unchanged pending the plan steward. Rollback is a revert of this single feature commit; no schema or contract migration is involved. Next action is independent review and CI on the pushed SHA.
