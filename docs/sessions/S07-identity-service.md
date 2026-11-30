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

Host development and test services on CT 600 using portable configuration and secrets outside source. Use disposable identities and independently trusted test roots. Discord provides identity and entitlement. No independent username/password registration. Verify membership and roles server-side. Implement one registered HWID-bound device per Discord account, plus secure revocable device authentication. HWID alone is insufficient. Provide server-managed Remember Me and short-lived sessions, with bounded verification and streams. Restrict HWID inspection and resets to authorized administrators using private Discord support tickets, legitimacy review and restricted server-checked commands. Audit resets and security events and protect sensitive data. No user-controlled or automatic reset.

## Tests to run

Test one-CPU batches, sustained per-identity rejection while an unrelated account can authenticate, exactly-once refunds, proxy/app headers, live caps, generic denials, device enroll/mismatch/revocation, private audited admin-only resets, stale roles and exact expiry/revocation. Exercise first and returning Remember Me starts and deny later unauthorized download requests with zero bytes. Record declared load envelope.

## Acceptance

Q07–Q09 pass including F-01 under concurrent pressure, bounded 429/503 and healthy unrelated traffic. Enforce the OD-04 role matrix on startup and each protected binary request. Customer gets Stable only. Beta Tester gets Stable and Beta. Developer and Admin get all three channels. Scope authorization to the selected release and profile. Stage only after policy gates. Capture sanitized DB state and request-ID joins.

## Stop conditions

Use CT 600 for development and tests only. Public production distribution, live production users and production hosting are outside the campaign. Choose and test technical token lifetimes, rate limits, quotas and revocation behavior. Route any required shared interface change through the contract steward. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S07.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
