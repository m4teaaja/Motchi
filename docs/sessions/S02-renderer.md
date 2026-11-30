# S02 · Native graphics and scheduling engineer

You are responsible for **GFX-01, GFX-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00. S01/S03 work in parallel |
| Capability | Strong C++/graphics model, high to very high reasoning |
| Allowed edits | `client/runtime/gfx/`, `client/runtime/overlay/`, `tests/unit/gfx/`, `tests/integration/gfx/`, `tests/visual/gfx/`, and `docs/handoffs/S02.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-002/003 and native rendering migration rows. A `native/src/gfx/`, `native/src/overlay/`, `native/harness/`, `docs/BENCHMARKS.md`. B `GlRenderContext.java` and final GL fault limits. [Native game integration findings](../research/NATIVE_GAME_INTEGRATION_FINDINGS.md) items 1–4 and 10: real-process teardown trace and the `OverlayWindow` WM_CLOSE defect. |
| Shared interfaces | Use fixed public Runtime V1, draw-list and model/UI interfaces. Overlay alone owns the D3D render loop and resource lifetime. |

## Scope and expected changes

Retain D3D12/DirectComposition and text pipeline. Adapt target viewport and owner handles, no concealment. Refactor scheduling/lifetime for owned standalone process and separate test fault controls. Replace legacy logging coupling.

## Tests to run

Test frame coalescing, inactive waits, batch count, glyph/default fallback generations, DPI, busy retry, fence/device/OOM and window recovery in a disposable desktop. Include external `WM_CLOSE` to the overlay window and main-window selection. Capture resource teardown and compare it to A and to the B 02G real-process trace: stop, idle wait, release on the owning thread, window destruction, join.

## Acceptance

Use dummy or diagnostic render components to prove rendering with ClickGUI open and closed, repeated open/close, screen transitions, resizing, fullscreen transitions, minimize/restore, resource cleanup at shutdown, and low render and idle overhead. ClickGUI visibility cannot start, stop, suspend or destroy rendering. Use synthetic host transitions where necessary and track the Minecraft-specific matrix separately in S13. [OD-09 acceptance](../quality/TEST_STRATEGY.md#owner-acceptance-matrices)

Q04 passes in controlled GPU harness. Q15 counters show no idle renders after settlement and bounded recovery. No premature release of GPU resources.

## Stop conditions

Stop when captured fixture records are available. Escalate required Windows/renderer mode assumptions instead of adding alternate graphics pipeline. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S02.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
