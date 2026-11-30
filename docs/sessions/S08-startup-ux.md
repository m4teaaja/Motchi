# S08 · Win32 startup UX/controller engineer

You are responsible for **UX-01, UX-02** in the Motchi product workspace. Treat the two source repositories in the [audit](../research/SOURCE_REPOSITORY_AUDIT.md) as read-only. Operate within the assigned paths. Canonical Stage 0 remains blocked. Historical game integration cannot be substituted for an approved trusted product entry point. Initial features are Motchi UI, benign demo modules and FPS Display. Continue this session only.

| Dispatch field | Value |
| --- | --- |
| Prerequisites | S00; can start with fixtures while S05–S07 run |
| Capability | Strong Windows UI model, medium to high reasoning |
| Allowed edits | `client/startup/` except `client/startup/launch/`, `tests/unit/startup/`, `tests/integration/startup/`, `tests/visual/startup/`, and `docs/handoffs/S08.md` |
| Common reading | [Agent rules](../../AGENTS.md), [PLAN](../../PLAN.md), [architecture](../architecture/ARCHITECTURE.md), [open decisions](../OPEN_DECISIONS.md), [test strategy](../quality/TEST_STRATEGY.md), [Git workflow](../development/GIT_WORKFLOW.md), [release workflow](../development/RELEASE_WORKFLOW.md) |
| Session reading | Startup architecture and ADR-007, OD-05, Q03/Q11. B `clickgui/staged-host/poc/clickgui/hook/InteractiveStage1.java` as behavior reference. A theme constants as optional branding reference. |
| Shared interfaces | Use startup framing from S00 and narrow S06 launch interface. Shell consumes sanitized entitlements/progress and emits cancellation intent. Message generations protect all asynchronous transitions. |

## Scope and expected changes

Build one native accessible window for the standalone development and QA lane with custom styling, Discord authentication, authorized build selection, progress, success close and generation-safe cancellation. First start covers membership, roles and device registration. Returning Remember Me users go directly to build selection after secure device authentication and current server-side entitlement checks. The UI handles redacted state and never blocks on network or renderer callbacks.

## Tests to run

Test screen reader/keyboard, DPI/IME/high contrast, accessible Discord and device flow, late and duplicate progress, rapid retry, cancellation at each stage, closed window races and no secret in dumps/logs/argv.

## Acceptance

Q03/Q11 mock and accessibility acceptance, bounded UI acknowledgement, no second generic progress window. Controller ownership, credential cleanup, UI design and accessibility are reviewed. Recoverable failures show exactly Retry, Continue without Motchi and Exit. Retry issues a fresh bounded attempt. In the game flow Continue safely resumes normal Minecraft startup without Motchi and Exit aborts Minecraft startup. Exercise equivalent outcomes with standalone fixtures and prove no indefinite JVM suspension in S13, including when the dialog is unattended.

## Stop conditions

Stop at standalone startup surface. Final branding remains deferred. Keep shared contract changes with the steward. Preserve scoped evidence for completed independent work and classify blocked or unrun tests correctly.

## Handoff

Write `docs/handoffs/S08.md` with package IDs, baseline/revision and artifact digests, completed and remaining work, exact edited files and imported source provenance, exact test commands and scope-specific results, evidence paths, known defects, design decisions and blockers. Record any trust/profile changes, rollback/recovery and next recommended session. Use the [handoff checklist](SESSION_INDEX.md#handoff-checklist). Verify the approved starting revision and owner identity, work on the assigned branch/worktree and follow the Git workflow for tests, atomic commits, PLAN progress, push and PR or integration handoff. Escalate contract changes to S00 or the named contract steward before committing them. Never advance a blocked production gate.
