# S02 independent fixture callback lifetime review

**2026-12-03 · REVIEWED_PASS**

Reviewed verified remote `codex/s02-lifecycle-correction` head `2c0f0a303dd6b24641a909a9f2a46d2d70a9cded` against prior reviewed candidate `cdf6407a7033b9a624bb0f47cea39f93a16d3bd1`. Test commit `db278bfd049d5205a4adc7523c77ea0213a4a00f` moves two declarations in `test_overlay.cpp`. The remaining two changed paths record implementation evidence. The `client/runtime` tree is identical at both candidates (`97e391bcff58d5b15a6aabfd3616e04312e7d22f`), preserving the reviewed retry and placement fixes. [Prior independent review](https://github.com/m4teaaja/Motchi/blob/f53d3709a501b216ec63829853cd60d743ddd380/docs/handoffs/S02-LIFECYCLE-FINAL-REVIEW.md)

## Disposition

The P3 fixture lifetime finding is closed. `injectedWakeRequests` and `destroyInjected` now precede their respective `Fixture f`. Both tests explicitly wait for `f.stop()` on success. A timed-out `REQUIRE` throws, and reverse destruction runs the fixture's bounded stop and thread-exit check while the captured atomic, fake state and fake guard are still alive. A successful stop requires the render thread to have exited. [Slow-tick fixture](../../tests/integration/gfx/test_overlay.cpp#L450-L489) · [Disable fixture](../../tests/integration/gfx/test_overlay.cpp#L491-L533) · [Fixture stop and destructor](../../tests/integration/gfx/test_overlay.cpp#L250-L269) · [Exit check](../../client/runtime/overlay/src/overlay.cpp#L1113-L1129) · [Throwing assertion](../../tests/unit/gfx/gfx_test.h#L116-L123)

## Independent checks

- **PASS** fresh strict Windows 11 x64 Debug configure with `cmake --preset windows-msvc-debug -DMOTCHI_GO_EXECUTABLE=<locked-go.exe>` and build with `cmake --build --preset windows-msvc-debug --target integration_overlay --parallel 2`. Toolchain identity SHA-256 `ab7df4944727dfb79d13ff926d8382c99ce1fc85bf88c9447af1200785684593`. `integration_overlay.exe` SHA-256 `4a74db0b2269789111e385005f577eec8c467da803f7c897295ab0484764db6d`.
- **PASS 2/2** with `ctest --test-dir out/build/windows-msvc-debug --output-on-failure -R '^integration_overlay\.warp\.window-event-(retry-deadline-survives-render-wakes|disable-unhook-honors-retry-deadline)$'`. Assertion-timeout unwinding was verified in source and was **NOT_RUN** as a forced timeout.
- **PASS** baseline-to-candidate whitespace and runtime tree identity checks.

## Implementation and hosted evidence

The implementation author recorded locked Debug build **PASS**, focused lifecycle CTest **PASS 9/9**, and all three WARP WinEvent cases **PASS 10/10 each** on their build. The full non-hardware implementation suite was **NOT_RUN**. Hosted CI was **NOT_RUN** for the exact candidate. GitHub returned no push, pull-request, or dispatch runs or combined status entries, and the branch is outside the configured push filters. [Implementation evidence](../quality/runs/standalone/S02-WINDOW-EVENT-LIFECYCLE.md) · [Workflow filters](../../.github/workflows/ci.yml#L16-L24)

The steward can record the scoped review disposition in PLAN. Green CI on the exact candidate remains an integration prerequisite. This review-only checkpoint can be reverted independently.
