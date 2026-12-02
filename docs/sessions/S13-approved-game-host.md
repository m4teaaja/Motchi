# S13 · Approved platform integration and game QA engineer

You are responsible for **HOST-03** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S12 for acceptance. OD-01 is decided but technically unresolved. Review the existing proofs of concept and validate the complete secure supported bootstrap and host interface with independent review. Clear the concrete mechanism and disposable QA boundary before real-game work. |
| Capability | Most capable platform model, very high reasoning |
| Allowed edits | `client/host/minecraft/`, `tests/game-qa/approved-host/`, `docs/quality/runs/game/`, and `docs/handoffs/S13.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-007 amendment, binding OD-01 and independent evidence, S12 verdict, Q05/Q14/Q15, B final handoff and RUN-NEW-2, A compatibility profile limits. [Native game integration findings](../research/NATIVE_GAME_INTEGRATION_FINDINGS.md): research-only harness results covering re-entrant frames during world load, fullscreen modes, AFK/focus throttling and capture method. They are not an approved host mechanism. |
| Shared interfaces | Use Runtime V1 with approved explicit host interface. Seek steward review if surface/input timing needs an additive capability. Release target/package changes require S11/S12 review. |

The [S13 status record](../handoffs/S13.md) is authoritative for current permission, remaining experiments and measurable exit criteria.

## Scope and expected changes

Keep provisioning semantics transport-neutral. Establish the entire supported OD-01 flow: one configured JVM argument, regular launcher start, temporary JVM suspension, verified temporary loader, Discord/device auth and current entitlement checks, authorized build selection, fresh signed runtime download and verified initialization, normal resume, loader termination and temporary cleanup once no longer needed. No permanent installation or additional setup. Preserve normal visibility, scoped input, supported activity updates and fallback on unsupported modes. Use disposable QA instances and copied worlds.

## Tests to run

Run Q14 exact artifact versions all channels, unsupported rejection, init fault, normal/interrupt exit, cursor/focus/DPI/fullscreen matrix, RUN-NEW-2 and perf/soak under approved budgets. Verify no primary install changes. Cover the carried B 02G requirements in the HOST-03 row of PLAN, including in-game device loss, exclusive fullscreen with frame-accurate capture, non-reentrant events and no module unload while active. Verified native provisioning remains a technical gate under ADR-004. Cover the OD-07 matrix in Q14, with evidence per claimed combination, and the OD-09 diagnostic overlay lifecycle. For OD-05 test exactly Retry, Continue without Motchi and Exit, normal resume without Motchi, safe abort and no indefinite suspension even unattended.

## Acceptance

Independent startup and host review, full flow demonstration, exact profile evidence, provenance, signed artifact identity and bounded safe cleanup. Canonical Stage 0/G2 and canonical G4 stay BLOCKED / NO-GO until qualifying evidence and review. Reference G3/G4 are separate blocked gates. Final reviewer checks any invalidated gate before S14.

## Stop conditions

Mark the affected test BLOCKED if the concrete supported mechanism, review, profile data or supported API is missing. Continue authorized evidence review and isolated validation. No insecure remote debugging, debugger exposure, arbitrary remote execution, injection, concealment, capture suppression, unapproved hooks, transformations or historical fallback. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S13.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
