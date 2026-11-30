# S14 · Release readiness lead with independent acceptance

You are responsible for **PROD-01** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S12 and S13 exact-artifact evidence, production prerequisites and owner-only publication decisions under OD-08/11 |
| Capability | Most capable security/SRE review model, very high reasoning |
| Allowed edits | `docs/releases/`, `docs/reviews/production/`, `docs/handoffs/S14.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | All owner decisions, independent Q16 evidence, S11 OPS proof, S12 review and S13 final artifact/account/host evidence. Read PLAN P8 and threat model. |
| Shared interfaces | Require final source/toolchain/bytes chain, approved trust-anchor distribution and key policy, and current rights. Verify OD-12 fresh download and cleanup, and the independently reviewed OD-01 startup and footprint. CT 600 is limited to development and test. Production hosting, public domains and actual rollout are outside the campaign. |

## Scope and expected changes

Assemble the readiness dossier and document production trust, monitoring, restore and rollout prerequisites. Evaluate custody, quorum, rotation, expiration, recovery, freshness and revocation, and record outstanding production decisions. Re-review any changed build/host/config/security input. Draft forward rollback and comms for authorized operator.

## Tests to run

Verify exact artifacts independently, approval inventory, failure mode restore with latest revocations/counters, key compromise drill, approved first-execution and upgrade trust, compatibility and accepted performance evidence.

## Acceptance

All Q gates applicable at production PASS or explicit policy-allowed disposition signed by owner and reviewer. No open blocking defect. Record distinct canonical and reference states. Record readiness or NO-GO with evidence. Production distribution stays NO-GO without the full evidence and explicit owner decisions. Only the owner approves and publishes Beta or Stable. A merge to main carries no release permission.

## Stop conditions

Stop with BLOCKED on missing approvals or evidence. S14 is a readiness scope. Keep public production infrastructure and publication outside agent execution. Eligible isolated Dev remains governed by S11 and OD-08. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S14.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
