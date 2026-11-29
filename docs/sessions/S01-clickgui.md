# S01 · Native UI migration engineer

You are responsible for **UI-01, UI-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00. S02/S03 consume frozen seams and may work in parallel |
| Capability | Strong C++ model, high reasoning |
| Allowed edits | `client/runtime/ui/`, `client/runtime/clickgui/`, `tests/unit/ui/`, `tests/visual/clickgui/`, and `docs/handoffs/S01.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-002/003, migration A visual rows and Q02/Q05. A `native/src/clickgui`, `native/src/ui`, `native/tests/{gui_fixture.h,test_ui.cpp,test_regressions.cpp}`, `native/src/gfx/draw_list.h`. |
| Shared interfaces | Use the frozen model and draw-list interface and Runtime V1 normalized event semantics. Keep UI adapters scoped to that layer. |

## Scope and expected changes

Capture original baseline from a disposable copy using same font/DPI, then migrate all visual widgets, layout, geometry and transition logic with MIT notices. Maintain exact defaults and deterministic mock clock.

## Tests to run

Replay expand/collapse/control animation, keybind/text/capture, hover delay, clipping and search, scrolling and drag. Compare supported viewport/DPI geometry and exact palette. Use mocks to measure per-layer invalidation.

## Acceptance

Q02 scoped CPU/visual evidence and smoke Q05 pass, with deterministic fixture commands and justified pixel masks. Agents own S01 pixel tests and the capture profile, including configuration, validation, corrections and final technical acceptance with independent review. Record that review and any uncovered hardware cases for S04. [Owner decision B](../OWNER_DECISIONS.md#b--pixel-tests-and-capture-profile)

## Stop conditions

Stop at UI composition. Request S00/S02/S03 review for seam changes; never add runtime/host ownership to UI. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S01.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
