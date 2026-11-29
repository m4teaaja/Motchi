# S04 · Native host and lifecycle engineer

You are responsible for **HOST-01, HOST-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00–S03 |
| Capability | Strong coding model, high reasoning |
| Allowed edits | `client/host/common/`, `client/host/standalone/`, `tests/integration/host/`, `tests/visual/host/`, and `docs/handoffs/S04.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Architecture contract, Q01–Q06, ADR-003/007. A `native/src/agent/input_router.cpp`, `native/src/overlay/api.cpp`, `native/tests/test_agent.cpp`. B `RuntimeSource.java`, `ProvisionedRuntime.java`, RUN-NEW-2 findings. [Native game integration findings](../research/NATIVE_GAME_INTEGRATION_FINDINGS.md): re-entrant frames, no-unload-while-active, stop before window destruction. |
| Shared interfaces | Consume Runtime V1 and synthetic host profile. Host owns capture/cursor leases and termination policy. No changes to dependency leaf implementations. |

## Scope and expected changes

Compose the owned standalone runtime target, complete host facades for normalized events and generations, implement normal input/focus and safe backing ownership. Configure harness sampling independently of gameplay.

## Tests to run

Replay ordinary pass-through, capture/restore, delayed and failure ready, duplicate start, overflow/release, init-close and restart cycles. Include nested host frame events during a blocking host operation, and a stop that times out (module stays loaded, no callback after destroy). Exercise one-window runtime desktop with approved observations.

## Acceptance

Use dummy or diagnostic render components to prove rendering with ClickGUI open and closed, repeated open/close, screen transitions, resizing, fullscreen transitions, minimize/restore, resource cleanup at shutdown, and low render and idle overhead. ClickGUI visibility cannot start, stop, suspend or destroy rendering. Use synthetic host transitions where necessary and track the Minecraft-specific matrix separately in S13. [OD-09 acceptance](../quality/TEST_STRATEGY.md#owner-acceptance-matrices)

Q01/Q03–Q06 scoped pass, no stale publication, exact close count, safe capture state. Record full-image baseline for integration.

## Stop conditions

Stop at Motchi-owned standalone executable. Any real Minecraft integration remains blocked pending S13. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S04.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
