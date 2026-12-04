# Orchestrator priority change · 2026-12-04

## Owner direction

- The temporary DEV-BOOTSTRAP priority is **withdrawn**. Work follows [PLAN.md](../../PLAN.md) and the binding [owner decisions](../OWNER_DECISIONS.md) for the full implementation again.
- No temporary bootstrap architecture. The DEV-BOOTSTRAP proposal package was not started.
- The DEV-BOOTSTRAP pause on hardening, TUF characterization and review work no longer applies.
- Quality gates are unchanged. Earlier owner decisions are not asked again. Existing implementations are reused.
- Roles: Luna (`gpt-6-luna`) implements. Claude Sonnet takes over when the Codex quota is exhausted. Sol (`gpt-6.2-sol`) performs independent reviews and never reviews its own work. At most one agent is active. No Astra models.

The blocker record `docs/handoffs/S13.md` on `codex/dev-bootstrap-blockers` stays valid as evidence. Its "next action" is superseded. S13 stays gated as recorded in PLAN.

## Candidate position

- Candidate `f3b7d537d178905a30c9c33950a92beb6b33b712`. CI run 47342968452 fails in `windows-native`; the [MOT-001 record](MOT-001-HARDENING-NEXT.md) and its exact-candidate recheck on `codex/mot-001-cfg-cet-evidence` attribute this to `foundation_pe_hardening` on the Go helper.
- That gate closes only through the native verifier qualification and cutover. The native durable store is the next step on that path and needs the owner approval listed in [S05](S05.md#approval-boundary-and-open-decisions) item (2): QA state directory, ancestor trust and filesystem profile.

## Next work package

`SVC-07a` on `codex/s07-browser-bind-audit`, based on `7002b33` (candidate plus the unintegrated SVC-03 regressions and the browser-binding reproduction).

The durable PostgreSQL service answers a valid Discord browser start with `503 not_ready`, because the successful claim transition stages no audit event ([S07](S07.md), "SVC-01 durable browser binding reproduction"). The lead treats the success-audit taxonomy as a contract steward decision, not an owner decision: it adds a mandatory audit record and changes no wire bytes, authorization or guard. The amendment still needs consumer review by an independent reviewer.

## WIP branches

`feature/PRV-01-02-provision`, `feature/SVC-01-03-service-v2`, `feature/UX-01-02-startup` and `fix/S02-idle-wakeup` are not merged and are kept as local reference, including their uncommitted files.

## State

Nothing was merged or pushed by this change. Rollback is a revert of this file's commit.

## Owner approval: native QA trust-state store · 2026-12-04

The owner approved the lead's proposal in the orchestration session ("Ja, freigeben"). It answers [S05](S05.md#approval-boundary-and-open-decisions) item (2) and the owner part of item (3), for standalone QA only.

| Topic | Approved |
| --- | --- |
| Location | `%LOCALAPPDATA%\Motchi\qa\trust-state\<environment>` |
| Filesystem | Local NTFS only. No network or removable volume, no roaming location, no reparse points or links |
| Access | Current user and SYSTEM only, no inherited entries |
| Sharing | QA copies share the store, serialized by an OS lock |
| Enrollment | One explicit first enrollment from a disposable test root. Missing state later fails closed; no silent reset |
| Limits | No import of Go state. No rollback-resistance claim against an administrator or disk restore |

Not covered: native provider cutover, production trust placement, signer or key custody. Still open for the S00 steward with consumer review: persisted schema, field mapping, error taxonomy and compatibility boundary (S05 item 1). Native durable tests DS-01 to DS-16 stay **NOT_RUN** until implemented.

Next package after SVC-07a is accepted: the S00 steward definition of that schema, then the isolated native store test target. One agent at a time.

## SVC-07a result and publication note · 2026-12-04

SVC-07a is accepted after independent re-review ([S07](S07.md)). The branch is **not pushed**: its ancestry up to `7002b33` carries local absolute paths in `S07.md` that the earlier `codex/svc-03-clean-publication` branch removed. Publish it as a clean branch on top of that publication state; do not push this branch as it is. No history is rewritten.
