# S10 · Performance and reliability engineer

You are responsible for **PERF-01, PERF-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S09; runs in parallel with S11 after input freeze |
| Capability | Strong performance model, high reasoning |
| Allowed edits | `tests/performance/`, `docs/quality/runs/performance/`, and `docs/handoffs/S10.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Performance budgets and Q15, A `docs/BENCHMARKS.md` plus native harness, B `docs/poc/{PERFORMANCE_BENCHMARK,RELIABILITY_REPORT}.md`, original evidence and S09 handoff. [Native game integration findings](../research/NATIVE_GAME_INTEGRATION_FINDINGS.md) items 8–9: indicative in-game renderer cost and the 26.3 AFK/focus throttling that invalidates unattended runs. |
| Shared interfaces | Preserve release-equivalent runtime and known external observation points. No instrumented code in shipping graphs. |

## Scope and expected changes

Reproduce overlay metrics, isolate helper and backend overhead, assess shutdown and portability, run representative paired warm/cold and long suites. Plan game-only runs but hold them until S13.

## Tests to run

Run capped/uncapped, idle/static/animation/settings/FPS, DPI/resolution, 30 starts and stress, timing/ETW and private bytes/time series. Use controlled reset only on an approved disposable host.

## Acceptance

Use dummy or diagnostic render components to prove rendering with ClickGUI open and closed, repeated open/close, screen transitions, resizing, fullscreen transitions, minimize/restore, resource cleanup at shutdown, and low render and idle overhead. ClickGUI visibility cannot start, stop, suspend or destroy rendering. Use synthetic host transitions where necessary and track the Minecraft-specific matrix separately in S13. [OD-09 acceptance](../quality/TEST_STRATEGY.md#owner-acceptance-matrices)

Q15 standalone outcomes include raw distributions, sample-size limits and cause validation before filing regressions. Record game-only coverage as BLOCKED pending full supported startup proof and independent host review. Use the OD-07 target matrix for qualification and claim only combinations with qualifying evidence.

## Stop conditions

Stop on unauthorized environment mutation or ambiguous stage results. File measurement-backed fixes for owning components and remeasure their revised exact artifacts. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S10.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
