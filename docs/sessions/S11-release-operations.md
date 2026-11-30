# S11 · Build, supply-chain and SRE engineer

You are responsible for **BLD-01, BLD-02, OPS-01** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S09; can run parallel with S10 |
| Capability | Strong build/SRE model, high reasoning |
| Allowed edits | `build/ci/release/`, release-specific workflows under `.github/workflows/`, `release/packaging/`, `release/repository/promotion/`, `infra/{local,test,staging}/` except `infra/local/service/` and `infra/test/integration/`, `tests/security/packaging/`, `tests/integration/operations/`, and `docs/handoffs/S11.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | P7, ADR-004/005, threat model, Q12/Q13, S05/S09 handoffs. A hardening/shader/release scripts. B promotion, renewal and final artifact review evidence F-03/F-05/F-07. |
| Shared interfaces | Treat frozen graph, TUF roles and artifact identity as inputs. No contract/key custody changes without review. |

## Scope and expected changes

Pin reproducible runners, Debug/Release and reviewable release candidate, deterministic unsigned artifacts, attestations, SBOM, secret and exact import/namespace/file gates. Author portable staging deploy, backup and restore playbooks for CT 600 under OD-02. Manage secrets outside the repository and isolate trust roots. Qualify automatic eligible Dev and exercise Beta/Stable verification and denial with disposable fixture roles. Compare exact artifact bytes across channels and record signed assignments, unique ordinals, CI/build evidence and approvals. Only the owner promotes or publishes Beta and Stable.

## Tests to run

Build twice and compare audited hashes. Insert each wrong package class in fixture and expect rejection. Run isolated restore and process-interruption around publication/migrations with verified recovery and monotonic snapshots.

## Acceptance

Q12/Q13 pass for exact candidate. Provide independent verification commands, gates including hardened PE findings and release graph. Staging actions require explicit isolated resources.

## Stop conditions

Use only assigned development/test services on CT 600 and preserve existing research services and Funnel outside that scope. Stop before public production distribution, unauthorized changes or secret duplication. If the scoped staging lane is unavailable, retain local fixture evidence and mark staging proof BLOCKED. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S11.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
