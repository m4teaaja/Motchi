# S12 · Independent architecture, security and readiness reviewer

You are responsible for **REV-01** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S09–S11 |
| Capability | Most capable review model, very high reasoning, independent of build authors |
| Allowed edits | `docs/reviews/`, `docs/handoffs/S12.md`, and `docs/handoffs/S12.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | All ADRs, source audit, threat model, PLAN and Q gates, signed artifact inventories and S00–S11 handoffs. Compare final research handoff, risk register and blocked canonical path. |
| Shared interfaces | Audit frozen architecture and exact artifacts. Owners implement corrections. Any host path needs separate approval and signed review. |

## Scope and expected changes

Independently inspect implementation/contracts/fixtures and evidence, rerun permitted isolated checks, review source rights, retention, threat closure and operational recovery. Check promotion of identical bytes, attribution/CI policy evidence, and that standalone processes/storage never become implicit production requirements. Establish decision docket and gate scopes.

## Tests to run

Exercise release signature/identity negative paths, F-01 and RUN-NEW regressions, concurrency, safe GPU/cursor ownership, release exclusions, stale session and rollback. Review performance limits and cold coverage.

## Acceptance

Revision-bound Q10–Q13 and relevant Q16 review verdict, scope and risk decisions recorded. Product gate remains blocked on prerequisites. No inferred success.

## Stop conditions

Stop if no independent review authority or artifacts. Route defects to owner and hold relevant gates. Do not approve a new host path on the author's assertion alone. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S12.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
