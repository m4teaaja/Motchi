# S13 · Approved platform integration and game QA engineer

You are responsible for **HOST-03** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S12 plus OD-01 startup and host approval with independent interface review. Preserve the original no-additional-client-components/processes requirement unless the owner expressly changes it. |
| Capability | Most capable platform model, very high reasoning |
| Allowed edits | `client/host/minecraft/`, `tests/game-qa/approved-host/`, `docs/quality/runs/game/`, and `docs/handoffs/S13.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-007, recorded owner approval and independent evidence, S12 verdict, Q05/Q14/Q15, B final handoff and RUN-NEW-2, A compatibility profile limits. [Native game integration findings](../research/NATIVE_GAME_INTEGRATION_FINDINGS.md): research-only harness results covering re-entrant frames during world load, fullscreen modes, AFK/focus throttling and capture method. They are not an approved host mechanism. |
| Shared interfaces | Use Runtime V1 with approved explicit host interface. Seek steward review if surface/input timing needs an additive capability. Release target/package changes require S11/S12 review. |

## Scope and expected changes

Keep provisioning semantics independent of the standalone helper process. Implement only the approved profile and adapter for Win11 x64/OpenJDK25/game 26.3. Preserve normal visibility, scoped input, supported activity updates and fallback on unsupported modes. Use disposable Prism and copied worlds.

## Tests to run

Run Q14 exact artifact versions all channels, unsupported rejection, init fault, normal/interrupt exit, cursor/focus/DPI/fullscreen matrix, RUN-NEW-2 and perf/soak under approved budgets. Verify no primary install changes. Cover the carried B 02G requirements in the HOST-03 row of PLAN, including in-game device loss, exclusive fullscreen with frame-accurate capture, non-reentrant events and no module unload while active. Verified native provisioning of the module is a prerequisite under the ADR-004 amendment, and it stays BLOCKED until OD-01.

## Acceptance

Approved profile acceptance, provenance, signed artifact identity and bounded safe client cleanup. Final reviewer checks any invalidated gate before S14.

## Stop conditions

If any approval, profile data or supported API is absent, stop with BLOCKED. Do not use debugger tricks, dynamic injection, old native start, transformation or research fallback. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S13.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
