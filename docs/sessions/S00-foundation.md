# S00 · Contract steward and build engineer

You are responsible for **FND-01, FND-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | P00 planning and the reviewed initial `origin/main` published to private [m4teaaja/Motchi](https://github.com/m4teaaja/Motchi) |
| Capability | Strong coding model, high reasoning |
| Allowed edits | `contracts/`, root build manifests and ignore rules, `build/toolchains/`, `build/ci/foundation/`, `.github/workflows/ci.yml`, PR templates and dependency configuration under `.github/`, `tests/contract/`, native basic `client/platform/windows/`, `client/runtime/core/`, and `docs/handoffs/S00.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Architecture with all ADRs, repo structure, migration matrix, Q01/Q12 and OD-10. A `native/src/host/abi.h`, `native/src/overlay/api.h`, `native/CMakeLists.txt` and `native/cmake/`. B `DemoRuntime.java`, `Backend.java`, `HostInfo.java`, `docs/poc/API.md`. |
| Shared interfaces | Own Runtime V1, transport-neutral provisioning states/data with a standalone pipe binding, HTTP, compatibility, artifact/evidence and data fixtures. Specify exact maximum frame lengths, readiness/error/cancel transitions, capabilities, compatibility sizes and required feature masks. |

## Scope and expected changes

Initialize product dependency/build topology, pin compiled/link tools and source provenance, publish contract golden fixtures and repository conventions. Pre-coordinate model, UI/draw and overlay entry seams so P1 branches can build against fixtures. Use `https://github.com/m4teaaja/Motchi.git`, verify the assigned baseline and Git author/committer identity, and work in a separate assigned branch/worktree. Limit freeze to the approved development scope. The standalone shell/helper are development adapters. OD-01 permits temporary files and processes with no permanent installation or extra setup beyond one JVM argument. The supported bootstrap still needs technical validation and independent review. OD-12 requires fresh runtime delivery with no persistent runtime cache. The steward reviews any necessary shared changes with affected consumers.

Implement actual GitHub Actions PR and main CI with named checks, pinned full action SHAs, read-only PR jobs, no checkout credential persistence, scoped artifacts, pinned secret scanning and dependency monitoring. Exercise a named aggregate check that cannot pass when a required job fails or is skipped unexpectedly. Test the fallback review procedure when branch protection is unavailable. Record effective check names. Define candidate traceability from source commit, optional immutable tag and digest to CI evidence and later signed channel assignment. Dev automation eligibility, owner-approved Beta and Stable, and promotion without rebuild follow the release workflow. Leave live publishing and signing authority to S11 and S14 per scope.

## Tests to run

Build clean C and C++ ABI checks on Windows, Go schema/pipe fixtures on Windows/Linux, run static dependency and packaging-graph check, prove mixed minor and malformed cases. Store lockfile and toolchain identifiers. Exercise PR CI and post-merge-equivalent checks, secret/forbidden-path rejection, workflow permissions and artifact traceability. Verify test-only inputs never reach release packaging.

## Acceptance

Q01 passes, hardening and dependency graph evidence exists, frozen fixtures are approved by consumers and independent source snapshot identifiers are recorded. Record a passing CI run and rejected fixture case, handoff with exact checks and package ownership, and the reviewable assigned branch. Advance the P0 row through the steward.

## Stop conditions

Stop before runtime, service or startup product implementation. Block if required platform/contract cannot be specified without expanding scope. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S00.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Verify outgoing commit metadata, make atomic commits and push your assigned branch. Prepare a PR or documented integration handoff with CI evidence and approval requirements. Never advance a blocked production gate.
