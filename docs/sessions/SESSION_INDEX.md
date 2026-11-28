# Development session index

Start one fresh implementation conversation per assigned prompt after P00. P00 delivered planning and established the private GitHub repository. The product code remains unstarted. Use the [master plan](../../PLAN.md), [agent rules](../../AGENTS.md) and [open decisions](../OPEN_DECISIONS.md) as shared context. Advice on model capability is relative to the available tools and context budget.

| Session prompt | Work packages | Dependency or start condition | Recommended capability |
| --- | --- | --- | --- |
| [S00 · Contract steward and build engineer](S00-foundation.md) | FND-01, FND-02 | P00 docs and reviewed private main revision | Strong coding model, high reasoning |
| [S01 · Native UI migration engineer](S01-clickgui.md) | UI-01, UI-02 | S00. S02/S03 consume frozen seams and may work in parallel | Strong C++ model, high reasoning |
| [S02 · Native graphics and scheduling engineer](S02-renderer.md) | GFX-01, GFX-02 | S00. S01/S03 work in parallel | Strong C++/graphics model, high to very high reasoning |
| [S03 · Native modules/settings/persistence engineer](S03-model-config.md) | MOD-01, MOD-02 | S00. S01/S02 work in parallel | Strong coding model, medium to high reasoning |
| [S04 · Native host and lifecycle engineer](S04-standalone-host.md) | HOST-01, HOST-02 | S00–S03 | Strong coding model, high reasoning |
| [S05 · Release verification and trust engineer](S05-release-trust.md) | REL-01, REL-02 | S00 | Security-capable model, very high reasoning |
| [S06 · Windows provisioning and secure handoff engineer](S06-provision-helper.md) | PRV-01, PRV-02 | S00. S05 fixture/qualification before acceptance | Security-capable model, very high reasoning |
| [S07 · Go service, authentication and persistence engineer](S07-identity-service.md) | SVC-01, SVC-02, SVC-03 | S00. S05 signed fixture before composed delivery acceptance | Security-capable Go/DB model, very high reasoning |
| [S08 · Win32 startup UX/controller engineer](S08-startup-ux.md) | UX-01, UX-02 | S00; can start with fixtures while S05–S07 run | Strong Windows UI model, medium to high reasoning |
| [S09 · Integration and independent fixture QA engineer](S09-standalone-integration.md) | INT-01, INT-02 | S04–S08 | Strong cross-stack model, high reasoning |
| [S10 · Performance and reliability engineer](S10-performance.md) | PERF-01, PERF-02 | S09; runs in parallel with S11 after input freeze | Strong performance model, high reasoning |
| [S11 · Build, supply-chain and SRE engineer](S11-release-operations.md) | BLD-01, BLD-02, OPS-01 | S09; can run parallel with S10 | Strong build/SRE model, high reasoning |
| [S12 · Independent architecture, security and readiness reviewer](S12-independent-review.md) | REV-01 | S09–S11 | Most capable review model, very high reasoning, independent of build authors |
| [S13 · Approved platform integration and game QA engineer](S13-approved-game-host.md) | HOST-03 | S12 plus OD-01 startup and host approval with independent interface review | Most capable platform model, very high reasoning |
| [S14 · Release readiness lead with independent acceptance](S14-production-decision.md) | PROD-01 | S12 and S13 exact-artifact evidence, required OD approvals | Most capable security/SRE review model, very high reasoning |

## Scheduling and ownership

- Merge S00 and freeze baseline contracts before starting other branches. S01/S02/S03 develop in parallel on narrow stable UI, draw-list and model seams. S04 owns the standalone composition point after each merges. Each feature owns its test subtree and links committed fixtures through public data seams.
- S05 release policy, S07 service and S08 startup mock work start after S00. S06 can implement transport and shell launch stubs off S00 but qualification depends on S05. In later validation S07 uses S05's signed fixture and S08 uses S06's launch interface. S06 alone owns `client/startup/launch/`. S07 owns `infra/local/service/`. S09 owns `infra/test/integration/`.
- S09 is the first end-to-end build. Branch fixes stay with component owners, with a new integration artifact and rerun on merge. S10 performance and S11 release/ops use S09's frozen candidate. They can proceed in parallel, with an exact artifact refresh if changes land. S12 is independent of authoring and controls the scoped sign-off. The plan steward integrates status changes.
- S13 remains blocked absent reviewed supported startup and host approval. The shell/helper and storage models are isolated development defaults. Their use cannot change the no-additional-components/processes requirement or prejudge OD-12. S14 is a production readiness decision and also requires verified S13 exact-artifact acceptance. The owner expressly authorizes any eventual rollout.

Use separate Git worktrees with one writer per owned subtree. Verify the approved branch start and repository-local owner identity. Follow the [Git workflow](../development/GIT_WORKFLOW.md), push your assigned branch and prepare a PR or integration handoff after tests. The maintainer enforces reviews and CI for the exact reviewed SHA. Freeze public interfaces in S00 and record their names/versions in each handoff. For a necessary change, open an ADR amendment with changed contract and golden fixtures, ask the steward and all affected consumers to review, publish versioned fixtures, then merge the steward's branch before dependents resume. Avoid broad format changes or cross-owner edits as part of feature work.

## Handoff checklist

Record the session ID, role, package/Q IDs and baseline/commit. List completed work, exact changed files and original source+license provenance, remaining work, decisions and known defects. Report each test's exact command, environment, artifact hash, intended scope, PASS/FAIL/BLOCKED/NOT_RUN and evidence path. Redact secrets. State owner dependencies, unavailable approvals, rollback plan, proposed PLAN progress, branch and pushed SHA, CI/reviewer disposition or PR link, and next action. If work is blocked, preserve any verified independent output and state the precise missing prerequisite. Never assume a later agent has access to this conversation.
