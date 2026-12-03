# S02 standalone WinEvent lifecycle correction

## Test callback-state lifetime correction · 2026-12-03

Baseline `cdf6407a7033b9a624bb0f47cea39f93a16d3bd1`; test-only commit `db278bfd049d5205a4adc7523c77ea0213a4a00f`; finding from independent review `f53d3709a501b216ec63829853cd60d743ddd380` ([report](https://github.com/m4teaaja/Motchi/blob/f53d3709a501b216ec63829853cd60d743ddd380/docs/handoffs/S02-LIFECYCLE-FINAL-REVIEW.md)).

The two atomics captured by the render-thread test callbacks now precede `Fixture` in local declaration order. On any assertion failure, stack unwinding destroys the Fixture first; its destructor requests stop and joins the render thread before the callback state is released. No product code or behavior changed.

| Classification | Check / result |
| --- | --- |
| **PASS** | Locked Debug configure/build: MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4. Toolchain identity SHA-256 `ab7df4944727dfb79d13ff926d8382c99ce1fc85bf88c9447af1200785684593`. |
| **PASS** | Focused lifecycle/WARP CTest — 9/9. |
| **PASS** | WARP WinEvent lifecycle repeat — 3 cases, 10/10 each (30/30 total). |
| **PASS** | Final Debug `integration_overlay.exe` SHA-256 `5c248f4eafcef0867dbcc430ab1e63d1c1586241f45d9b3ce237b2410895ccfe`; `git diff --check`; pinned Gitleaks scan of `tests/integration/gfx/test_overlay.cpp`. |
| **NOT_RUN** | Full non-hardware suite and hosted CI; `codex/**` remains outside configured push filters. |

Implementation status **COMPLETE**; scoped tests **PASS**; independent review **NEEDS_REVIEW** on the exact new head.

## Correction after independent re-review · 2026-12-03

Baseline `7407943f6ef6c4637950675158b188d31dd7a29b`; implementation commit `300134458d21cd2b9ce97b67852a4236a99ceb30`; review findings `0bec88f2d205576a7e96998b30b2faed054c191a` ([review report](https://github.com/m4teaaja/Motchi/blob/0bec88f2d205576a7e96998b30b2faed054c191a/docs/handoffs/S02-LIFECYCLE-CORRECTION-REVIEW.md)).

### Changes

One render-thread `updateTracking(visible)` path now serves normal tracking and `disable()`. A same-state pending retry is gated until its deadline; a new visibility request is attempted promptly, and any failure starts a new 250 ms deadline from a monotonic reading taken after the API returns. Thus slow work earlier in a tick and a disable-time failed unhook cannot shorten the retry interval. `disable()` still calls `OverlayWindow::setTracking(false)` immediately; that method clears callback routing before attempting unhook.

The fake WinEvent API now records a completed timestamp before release-publishing the attempt count. The retry timing case pauses the render thread for 350 ms before the first failed hook attempt, queues an invalidation during that slow tick, then continues sending invalidations while the retry is pending. It requires two nonzero ordered timestamps before subtracting and confirms a render wake was observed. The disable case injects the destroy callback on the render thread, makes the first location unhook fail once, then verifies a repeated wake cannot cause an early retry.

### Verification

| Classification | Check / result |
| --- | --- |
| **PASS** | Strict locked Debug configure and `integration_overlay` build: CMake 3.31.6-msvc6, Ninja 1.12.1, MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, Go 1.27.4. Toolchain identity JSON SHA-256 `ab7df4944727dfb79d13ff926d8382c99ce1fc85bf88c9447af1200785684593`. |
| **PASS** | Focused CTest `-R 'window-event|warp.coalescing-and-idle'` — 5/5. |
| **PASS** | WARP event lifecycle repeat `-R 'integration_overlay.warp.window-event' --repeat until-fail:10` — 3 cases, 10/10 each (30/30). |
| **PASS** | Final `integration_overlay.exe` SHA-256 `cbb3e7048dbfa5c63ff8246a54b1d1732b36c6d06fcbe286161d803f7ea43d01`; `git diff --check`; pinned Gitleaks 8.30.1 scan of staged implementation paths. |
| **NOT_RUN** | Full non-hardware CTest suite and hosted CI for this `codex/` branch. Current workflow push filters exclude the branch. Prior hosted run `47014172232` on the earlier candidate had the existing provisioner CFG/CET failure (86/87). |

Implementation status **COMPLETE**; scoped tests **PASS**; independent review **NEEDS_REVIEW** on the exact new pushed head. No source was imported and no contract, trust-policy, game-host or release scope changed.

## Independent-review correction · 2026-12-03

Baseline `0a1376506ef96a793468d7dd1f2396c05b8705ab`; implementation commit `97169526787ba4fd7c2b4a037c1a04829732834c` on `codex/s02-lifecycle-correction`; review findings `788bfafafc55880a5b309afde51980433337808e`.

### Changes

After `setTracking(true)` completes a partial subscription, the render loop consumes the placement-dirty signal and reads the current target origin during the same tick. This closes the race where the owner moved after an earlier origin read but before the location hook became active. A per-visible-state retry deadline now gates repeated WinEvent registration and deregistration attempts. Other render/message wakes preserve that deadline; a visibility transition bypasses an obsolete deadline so the requested tracking state changes promptly.

The deterministic integration coverage uses an optional copied per-instance `WinEventApi` value in `OverlayOptions`. Product instances leave it empty and use the real Win32 APIs. The tests move the target inside the successful missing-hook registration call before the callback pair is active, then assert full-viewport overlay placement matches the target client rectangle. A second test drives repeated frame invalidations between retries and checks that successive location-hook attempts are separated by at least 200 ms, consistent with the 250 ms deadline.

### Verification

| Classification | Check / result |
| --- | --- |
| **PASS** | `cmake --preset windows-msvc-debug -DMOTCHI_GO_EXECUTABLE=<locked-go.exe>` followed by `cmake --build --preset windows-msvc-debug --target integration_overlay --parallel 2`. Strict identity: MSVC 19.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Go 1.27.4. Toolchain identity JSON SHA-256 `ab7df4944727dfb79d13ff926d8382c99ce1fc85bf88c9447af1200785684593`. |
| **PASS** | Focused CTest `-R 'window-event|warp.coalescing-and-idle'` — 4/4: `window-event-lifecycle`, `window-event-recovery-refreshes-placement`, `window-event-retry-deadline-survives-render-wakes`, and `warp.coalescing-and-idle`. |
| **PASS** | WARP idle repeat `-R 'integration_overlay.warp.coalescing-and-idle' --repeat until-fail:10` — 10/10. |
| **PASS** | Final Debug `integration_overlay.exe` SHA-256 `fa0f7b2e2673c5c865ad95d88a75586b6bbd34b281f7947ff4a9fbbf031be32d`; `git diff --check`. |
| **FAIL (test setup, corrected)** | Initial placement case configured both registration slots to fail but asserted the single-slot count. The test now leaves the destroy slot successful and isolates location-hook recovery; scoped rerun passed with all assertions retained. |
| **NOT_RUN** | Full non-hardware CTest suite. The previous candidate's hosted CI `47014172232` had the known unrelated provisioner CFG/CET failure at 86/87; check CI for the pushed correction SHA independently. |

Implementation status **COMPLETE**; scoped tests **PASS**; independent review **NEEDS_REVIEW** on the exact pushed SHA. No imported source, contract, trust-policy, game-host or release changes. [Independent review handoff](https://github.com/m4teaaja/Motchi/blob/788bfafafc55880a5b309afde51980433337808e/docs/handoffs/S02-LIFECYCLE-REVIEW.md).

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

## Review-status reconciliation · 2026-12-03

The **NEEDS_REVIEW** lines above describe earlier snapshots. The callback-fixture lifetime finding was subsequently **REVIEWED_PASS** at `f3b604f87995e89c6cedaa81ebebc534cf35669b`. The original lifecycle/placement reviews and their findings remain preserved. Hosted CI for the exact candidate remains **NOT_RUN**; the existing provisioner CFG/CET failure remains visible and unresolved. This record does not claim full S02 acceptance.
