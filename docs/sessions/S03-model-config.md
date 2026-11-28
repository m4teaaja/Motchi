# S03 · Native modules/settings/persistence engineer

You are responsible for **MOD-01, MOD-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00. S01/S02 work in parallel |
| Capability | Strong coding model, medium to high reasoning |
| Allowed edits | `client/runtime/model/`, `client/runtime/config/`, `tests/unit/model/`, `tests/unit/config/`, `tests/integration/config/`, and `docs/handoffs/S03.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Migration model and settings rows, Runtime V1, Q06. A `native/src/app/`, core JSON/UTF, config and persistence tests. B `FpsDisplayModule.java`, `HudRenderer.java`. |
| Shared interfaces | Own native IDs and validators. Use Runtime V1 optional frame timing; never calculate game FPS from overlay presents. One scoped config store/preset API. |

## Scope and expected changes

Migrate typed settings/actions and harmless module catalog, port FPS behavior independently, add safe data import/forward read-only, preserve user files with atomic snapshots and bounded async worker.

## Tests to run

Test setting clamps/IDs, sampling cadence and stale timing, safe names, malformed/forward/absent versions, corrupt backup, interrupted writes, write arbitration and input during preset apply.

## Acceptance

Q06 passes with read-only future schema and recoverable old copies. Exact IDs and temp file boundaries documented. No credentials in these paths.

## Stop conditions

Stop if import requires editing original settings or if host sample is unavailable. Use synthetic samples and mark the real profile blocked. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S03.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
