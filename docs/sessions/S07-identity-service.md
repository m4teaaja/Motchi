# S07 · Go service, authentication and persistence engineer

You are responsible for **SVC-01, SVC-02, SVC-03** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00. S05 signed fixture before composed delivery acceptance |
| Capability | Security-capable Go/DB model, very high reasoning |
| Allowed edits | `service/`, `infra/local/service/`, `tests/integration/service/`, `tests/security/service/`, and `docs/handoffs/S07.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-006, threat model, Q07–Q09, OD-03/04. B `StagingBackend.java`, `docs/poc/API.md`, F-01, RUN-NEW-1/3 and overload/session fixtures. |
| Shared interfaces | HTTP schema and immutable release inventory adapter; DB schema is internal. Design documented locks or transactional invariants for grant and admission policy. |

## Scope and expected changes

Build isolated service with durable accounts, sessions and grants, scoped admin/audit, capacity-aware KDF, bounded ingress and artifact stream. Add delivery gates and fault responses. Coordinate exact target/hash authorization for an optional fixture cache with S06. Every cached reuse requires fresh online verification of entitlement, selected release and profile. Use disposable users.

## Tests to run

Test one-CPU batches, sustained per-alias rejection while unrelated account can authenticate, concurrent refunds, dummy hash, headers proxy/app, live caps, exact revocation/entitlement and zero data on denied routes. Record declared load envelope.

## Acceptance

Q07–Q09 pass including F-01 under concurrent pressure, bounded 429/503 and healthy unrelated traffic. Stage only after policy gates. Capture sanitized DB state and request-ID joins.

## Stop conditions

Stop before external endpoint, live users or production service. Owner decides unresolved identity, token and catalog policies. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S07.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
