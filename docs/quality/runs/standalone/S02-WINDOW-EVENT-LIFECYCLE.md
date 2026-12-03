# S02 standalone WinEvent lifecycle correction

**2026-12-03 · Europe/Berlin** · baseline `4f8b99faec82718c33b1379d9d10657b4df76cc5` · branch `feature/S02-window-event-lifecycle`

## Change

`OverlayWindow` now reports registration as complete only when both target-process hooks are installed. Partial registration leaves the callback route clear, retains successful handles for a missing-slot retry and writes a rate-limited diagnostic. The render loop schedules a 250 ms retry after any tracking transition failure. Deregistration still clears callback routing before OS calls, retains failed handles, returns failure and writes a rate-limited diagnostic. Shutdown remains bounded; no unhook wait was added.

A per-instance `WinEventApi` test seam substitutes only `SetWinEventHook`/`UnhookWinEvent`; product instances default to the Windows functions. The deterministic desktop case covers partial registration, later completion, failed deregistration, retained-callback inertness, retry success and diagnostics.

## Verification

Windows 11 x64, MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4. The locked Go archive SHA-256 was verified by `build/ci/foundation/install-tool.ps1` before extraction.

Final Debug `integration_overlay.exe` SHA-256: `6f75b622d3431114e19e1753ee222c4c7501ad99ee65102c9ee195e37026f026`. Toolchain identity JSON SHA-256: `ab7df4944727dfb79d13ff926d8382c99ce1fc85bf88c9447af1200785684593`.

| Classification | Command / result |
| --- | --- |
| **PASS** | `cmake --preset windows-msvc-debug && cmake --build --preset windows-msvc-debug --parallel 2` |
| **PASS** | `ctest --test-dir out/build/windows-msvc-debug --output-on-failure -R '^integration_overlay\.window-event-lifecycle$'` — 1/1 |
| **PASS** | `ctest --test-dir out/build/windows-msvc-debug --output-on-failure -R '^integration_overlay\.warp\.coalescing-and-idle$' --repeat until-fail:30` — 30/30 |
| **PASS** | Pinned Gitleaks 8.30.1 scan of all eight staged paths — no leaks found. |
| **FAIL (outside assignment)** | `ctest --test-dir out/build/windows-msvc-debug --output-on-failure -LE 'gpu-hw|foreground'` — 86/87. Existing `foundation_pe_hardening` reports `motchi_provisioner.exe` missing CFG and CET shadow-stack compatibility; other 86 tests passed. |
| **BLOCKED** | Foreground activation remains excluded by its existing `foreground` label; Windows denied activation in the prior S02 closure run. |
| **FAIL (existing blocker)** | [Hosted CI run 47012827846](https://github.com/m4teaaja/Motchi/actions/runs/47012827846) on code commit `19ddcb18c10a74abe7a5d71b700b9618815ed492`: all jobs except `windows-native` succeeded. Windows CTest was 86/87; the lifecycle case and WARP idle case passed, with only `foundation_pe_hardening` failing on the existing provisioner CFG/CET issue. `ci-gate` therefore failed. |

The first local targeted attempt had two incorrect expectations around `OverlayWindow::create()` and the tracking transition's dirty signal; the fixture was corrected to consume those signals explicitly. The final targeted run passed without weakening assertions. The existing helper CFG/CET failure is unchanged. No interactive foreground test, game integration, shared contract, release policy or deployment was changed.
