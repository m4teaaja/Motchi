# S09 · Integration and independent fixture QA engineer

You are responsible for **INT-01, INT-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S04–S08 |
| Capability | Strong cross-stack model, high reasoning |
| Allowed edits | `tests/integration/standalone/`, `tests/security/standalone/`, `infra/test/integration/`, `docs/quality/runs/standalone/`, and `docs/handoffs/S09.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Plan P5, all contract/ownership boundaries, Q01–Q12, build manifests and S04–S08 handoffs. Research final validation and remote failure semantics. |
| Shared interfaces | Use frozen contract bindings and exact staged manifest/target artifacts. Changes go to component owners. Test root distinct from production. |

## Scope and expected changes

Compose signed benign development runtime artifacts, local HTTPS/DB/identity, distinguish executable readiness from successful verification, exercise access, channel and fault matrices and preserve artifact/config hashes.

## Tests to run

Run three channels, denial, cancellation at each stage, tampered roots/target, incompatible profile, blocked identity and retry, first and returning Discord/device flows, the OD-04 role matrix, current entitlement checks, repeat fresh download with no persistent runtime cache, transient cleanup and all three bounded recoverable-error actions, 30 startup/stop races and no duplicate owner. Verify cancellation and before/after no-exec counters.

## Acceptance

Use dummy or diagnostic render components to prove rendering with ClickGUI open and closed, repeated open/close, screen transitions, resizing, fullscreen transitions, minimize/restore, resource cleanup at shutdown, and low render and idle overhead. ClickGUI visibility cannot start, stop, suspend or destroy rendering. Use synthetic host transitions where necessary and track the Minecraft-specific matrix separately in S13. [OD-09 acceptance](../quality/TEST_STRATEGY.md#owner-acceptance-matrices)

Q01–Q12 composed subset passes on product-equivalent artifacts, no cross-boundary security regressions, no leaked processes or files in success and recoverable fault cases.

## Stop conditions

Stop if any unknown executable would be launched or if a dependency contract needs edits. Hand failure and exact reproducible evidence to owner. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S09.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
