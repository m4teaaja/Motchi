# S05 · Release verification and trust engineer

You are responsible for **REL-01, REL-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00 |
| Capability | Security-capable model, very high reasoning |
| Allowed edits | `release/policy/`, `release/repository/fixtures/`, `tests/security/release/`, and `docs/handoffs/S05.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-004/005, threat model and Q10. A `native/src/update/{manifest.cpp,state.cpp,store.cpp}`, tests. B `ReleasePolicy.java`, `Signing.java`, `Manifest.java`, `docs/poc/RELEASE_UPDATE_POLICY.md`, final report. |
| Shared interfaces | TUF metadata and shared compatibility schema, private request and immutable inventory contracts. Do not alter published contracts yourself. |

## Scope and expected changes

Qualify pinned Go TUF provider on Windows/Linux, Ed25519, typed target schema, delegated role layout, independent roots, accepted versions/digests and clock rules with signed fixtures and scoped standalone state. Keep production trust-state location and approved enrollment open under OD-01/08. OD-12 requires fresh runtime downloads and no persistent runtime cache. Device credentials and trust floors have separate lifecycles. Define operator recovery and distinct artifact identity, display version, signed channel assignment and environment-scoped promotion ordinal with S11 handoff.

## Tests to run

Conformance and signed expected-failure tests for wrong environment, keys, cross-role, expiry, mixed/replayed metadata, corruption, root rotation, monotonic role/target state and concurrent access.

## Acceptance

Q10 policy cases pass with exact failure stage and no product launch. Provide independently generated test root and fixture hashes. No existing key material.

## Stop conditions

Stop if provider, trust-state or clock assurance falls short. File a replacement ADR for provider review; no handcrafted crypto fallback. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S05.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
