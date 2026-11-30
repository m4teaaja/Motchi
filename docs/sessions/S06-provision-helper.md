# S06 · Windows provisioning and secure handoff engineer

You are responsible for **PRV-01, PRV-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00. S05 fixture/qualification before acceptance |
| Capability | Security-capable model, very high reasoning |
| Allowed edits | `client/provisioner/`, `client/startup/launch/`, `tests/integration/provisioner/`, `tests/security/handoff/`, and `docs/handoffs/S06.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | ADR-004/005, startup flow, threat model, Q10/Q11. A `native/src/bootstrap/loader.cpp`, `native/src/update/{fs.cpp,http.cpp}`. B `Backend.java`, `SecureBootstrapLoader.java`, `ProvisioningClient.java`, `scripts/verify-staged-demo-loader.ps1`, F-07. |
| Shared interfaces | Go TUF policy and HTTP/compatibility/transport-neutral provisioning schemas. Use process framing only in the standalone adapter. S06 owns native launch consumer under `client/startup/launch/`; S08 owns startup UI and controller. |

## Scope and expected changes

Implement bounded helper for login/session, channel selection, signed verification, exact byte staging and cancellable typed events. Implement fixed verified executable handoff for the owned standalone case. Use Discord first-start authentication and secure device authentication for server-managed Remember Me. Recheck current device and entitlements before authorized build selection and each protected download. Download the selected runtime afresh every authorized startup, verify signed metadata and exact bytes and keep no persistent runtime cache. Clean up temporary files when no longer needed, subject to OS constraints. Route recoverable failures to S08 with bounded status and cancellation. Bind installed paired helper and process arguments to approved identities and private handles.

## Tests to run

Wrong TLS, origin/redirect, expired/tampered/mixed bytes, download stall/short/big, rollback, stale or corrupted trust state, revoked device or role, required fresh download on repeat startup, absence of cached runtime reuse, transient cleanup, partial writes, multi-start race, faulty child, replaced path/file/reparse, verified bytes and child execution accounting.

## Acceptance

Q10/Q11 pass and file identity proof reviewed. Verify helper exit, cleanup on success/failure/cancellation and absence of credentials and tokens in logs/argv. Cover bounded error transitions for Retry, Continue without Motchi and Exit with S08. Failed candidate never executes. Provide UI interface fixture.

## Stop conditions

Stop on unverifiable Windows launch-binding semantics, unavailable signed policy or unsupported trust assumption. Do not add arbitrary launcher, game start or bypass. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S06.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
