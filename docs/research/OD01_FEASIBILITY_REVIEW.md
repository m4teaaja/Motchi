# OD-01 early feasibility review (S13a)

**Date:** 2026-11-30  
**Scope:** Offline, read-only review of product decisions and retained B research evidence. No game/service was run; no approval is granted.  
**Conclusion:** OD-01 remains **DECIDED, technically unresolved**. No evidence names a supported, independently authenticated first entry point reachable from exactly one JVM argument. Canonical Stage 0/G2 and G4 remain BLOCKED / NO-GO; reference G3/G4 and distribution remain BLOCKED / NO-GO. B 02E/2805 is Java staged-loader research; 02G is separate unapproved native in-process research.

## Evidence labels and verdicts

- **[MEASURED]** Retained raw run/test evidence; scope is limited to that run.
- **[DOCUMENTED]** A repository report or cited vendor documentation records a claim; not independently revalidated here.
- **[INFERRED]** Conclusion from requirements or evidence limits.
- **FEASIBLE_EVIDENCED / PLAUSIBLE_UNPROVEN / OPEN / INFEASIBLE_AS_WRITTEN** retain their ordinary gate meanings: demonstrated in scope / partial adjacent evidence / unresolved / candidate conflicts with binding requirements.

Reference paths are relative to read-only `MOTCHI_REFERENCE_B`. Evidence digests were not available in the local audit; S13a must record SHA-256 for every retained raw file before using it as acceptance evidence. Never merge 02G claims into 02E/2805 results.

## Numbered first-execution checklist

| # | Requirement | Evidence (classification and scope) | Gap / verdict |
|---|---|---|---|
| 1 | Exactly one JVM argument; normal launcher start | **[MEASURED]** B 02E/2805 `evidence/poc/20261128-session-02e-fix/game-regression-2805.log` records QA runs. **[DOCUMENTED]** `docs/poc/FINAL_REPORT.md` describes staged premain. | Neither shows one-argument setup nor common-launcher independence. OPEN. |
| 2 | Argument reaches trusted entry and boundedly suspends startup | **[MEASURED]** B 02E/2805 `game-regression-2805/<channel>.json.stages.log` records downstream loader/auth/manifest/payload sequence before runtime init. | Staged-agent timing is not first-entry trust or product suspension. OPEN. |
| 3 | Secure temporary bootstrap | **[MEASURED]** `staged-loader-tests-2805.log:16-41` reports 40 fixture-suite passes. **[DOCUMENTED]** `FINAL_REPORT.md` describes separately trusted verifier authenticating loader bytes. | Fixture suite is rebuilt Java research; no proof one argument reaches/authenticates verifier. OPEN. |
| 4 | Identity, current entitlement, authorized build | **[MEASURED]** channel stage logs record QA auth/selection. **[DOCUMENTED]** `FINAL_REPORT.md` identifies QA credentials/adapter. | Not Motchi Discord/device binding or current product authorization. OPEN. |
| 5 | Fresh runtime each authorized start; no persistent cache | **[MEASURED]** Stable stage log records 24,537-byte fetch and manifest size/hash checks; staged-loader fixture measures empty runtime temp directory. | Empty fixture temp dir is not end-to-end cleanup or repeat-start proof. Native S05/S06 path unproved. PLAUSIBLE_UNPROVEN. |
| 6 | Signed metadata, integrity, profile, expiry and authorization before use | **[MEASURED]** `staged-loader-tests-2805.log:16-41` includes negative cases; channel stage log orders signature/payload checks before class load/init. | **[INFERRED]** JDWP trust assessment: downstream verification cannot authenticate its first instruction. Java pin/loader is not S05 TUF root or native exact-byte launch binding. PLAUSIBLE_UNPROVEN. |
| 7 | Resume normal startup; session-long overlay | **[MEASURED]** Three raw 02E/2805 channel JSONs (Stable, Beta, Dev) record copied-world entry/exit. **[DOCUMENTED]** `FINAL_REPORT.md:31,65` describes in-memory loading and mutable QA paths. | These runs use research staged premain; not approved host or native overlay lifetime. PLAUSIBLE_UNPROVEN. |
| 8 | Terminate loader and clean temporary files | **[MEASURED]** fixture checks empty runtime temp directory; `cleanup-final.log:86-89` records settings, copied worlds and forward cleanup. | **[DOCUMENTED]** `FINAL_REPORT.md:31,65` notes in-memory load and mutable QA paths. No complete product crash/cancel/file-lock chain. PLAUSIBLE_UNPROVEN. |
| 9 | No permanent install or extra setup | **[DOCUMENTED]** B verifier was separately provisioned; QA paths are mutable. | Not proof of OD-01 footprint. OPEN. |
| 10 | No debugger exposure, arbitrary execution, injection, concealment, capture suppression or unapproved hooks | **[DOCUMENTED]** ADR-007 cites JDK 25 JPDA/JDWP documentation; `NATIVE_GAME_INTEGRATION_FINDINGS.md` records 02G class transformation/render/close hooks. | Stock JDWP and 02G are not approved candidates. Those mechanisms are INFEASIBLE_AS_WRITTEN; OD-01 overall OPEN. |
| 11 | UI/controller avoid network/render waits; no indefinite suspension | **[MEASURED]** fixture suite has timeout/cancel cases (`staged-loader-tests-2805.log:16-41`). | Does not establish S08 host arbitration, recovery actions or unattended game behavior. PLAUSIBLE_UNPROVEN. |
| 12 | Claim only evidenced OD-07 profiles | **[DOCUMENTED]** 02E/2805 reports one Win11 x64, Temurin 25.0.5.1, MC 26.3, Prism, NVIDIA profile. **[DOCUMENTED]** 02G is a separate one-profile research harness; `NATIVE_GAME_INTEGRATION_FINDINGS.md` keeps Q14 blocked. | No common-launcher/vendor/GPU/DPI matrix. **[DOCUMENTED]** NVIDIA result belongs to 02G only. PLAUSIBLE_UNPROVEN. |

## First trusted entry point — stop gate

**[INFERRED]** Trust must precede every downloaded loader/runtime instruction. B's separately provisioned verifier and downstream 02E/2805 checks do not identify a first trusted entry reachable from the JVM argument. A signed temporary EXE/DLL also needs an authenticated caller; a publisher signature alone does not explain who starts it.

| Candidate | Evidence and status |
|---|---|
| Stock JDWP argument | **[DOCUMENTED]** ADR-007's documented invocation lacks authenticated peer identity/trusted application boundary. INFEASIBLE_AS_WRITTEN. |
| `-javaagent` / B staged premain | **[DOCUMENTED]** B used staged premain with a separately provisioned verifier; 02G's agent is research-only. **[INFERRED]** No supported API, argument-to-entry path, initial trust anchor, or normal-startup coverage is evidenced. CLOSED / do not pursue as product route. |
| Temporary executable/DLL | No authenticated caller named. OPEN hypothesis only; stop unless caller, supported API, root placement and immutable-byte binding are demonstrated. |
| Built-in launcher or OS facility | Hypothesis only. No supported API/version, one-argument propagation, initial trust anchor, or common-launcher normal-startup coverage is named in this evidence. Stop if none qualifies. |

**Decision:** Do not stage or keep open a `-javaagent` route. No candidate currently qualifies. If no supported facility can be named and demonstrated, report OD-01 infeasible under current constraints and return alternatives to the owner; do not substitute JDWP, injection, 02G, a custom launcher, preplacement or an installed helper.

## S13 gates and evidence required

S13 remains BLOCKED until all applicable gates below pass on reviewed exact artifacts:

1. **Bootstrap:** supported API and common-launcher coverage; one argument reaches first trusted instruction; identify initial trust anchor, trust-floor location, publisher/root policy, immutable bytes, bounded suspend/resume and failure behavior. Independent host/security review required.
2. **S05 provider qualification:** independently qualify pinned Go TUF provider and policy/fixtures; root enrollment and rotation, trust-floor placement, rollback/replay/expiry, corrupt state, recovery/forward issue, wrong roots and environment. No activation for wrong root, replay, expiry or substitution.
3. **S06 exact-byte handoff:** prove current authorization, profile checks, fresh download per start, immutable verified bytes through execution and cleanup/cancellation. No TOCTOU.
4. **In-process loading:** if proposed boundary loads native code in-process, first obtain the required ADR-004 amendment and independent review. No implicit assumption change.
5. **S12:** independent acceptance verdict and evidence package must be complete before S13 game acceptance.
6. **Q14:** exact-artifact single-argument end-to-end startup, recovery actions, normal resume, cleanup and session overlay across only the claimed approved profile matrix.
7. **Q15:** exact-artifact startup/idle/frame/lifetime/soak and performance evidence against approved budgets; retain overlay lifecycle, device-loss and performance results.

Evidence package: source/artifact/toolchain digests, raw logs and assertions, sanitized profile and environment, provenance, PASS/FAIL/BLOCKED/NOT_RUN classifications and independent reviewer identity/verdict. Record digests for the B files listed below before citing them as reproducible evidence.

## S13a decisive experiment plan (priority order)

| # | Experiment | Pass condition / stop condition | Approval boundary |
|---|---|---|---|
| 1 | Clean owned fixture: prove one argument reaches documented, independently authenticated entry point with zero Motchi preplacement. | Pass only with named supported API, one-argument path, initial trust anchor and normal-startup coverage. **Stop** if no supported facility qualifies; no agent/JDWP fallback. | Owned fixture is allowed; any host/API clearance is not granted here. Owner + independent host/security clearance required before real-game work. |
| 2 | Owned fixtures: trace bootstrap → S05 TUF → S06 exact native bytes. | Require zero activation on wrong roots, replay, expiry or substitution; fail closed and preserve exact artifact identity. **Stop** on trust-floor, enrollment/rotation/recovery or TOCTOU gap. | Owned fixtures only; S05 provider qualification and independent review required. |
| 3 | First/returning device authorization, mid-session revocation, fresh repeat downloads, cancellation/crash cleanup. | Require current server authorization each request/start, new authorized download each startup, revocation takes effect per policy, and safe cleanup. **Stop** on reuse, stale grant, leaked/partial activation or unsafe cleanup. | Isolated disposable service/account authorization required; no production credentials. |
| 4 | After explicit clearance/review, one normal disposable game launch: bounded suspend/resume, three recovery actions, unattended timeout. | Require normal resume/abort, Retry / Continue without Motchi / Exit, bounded timeout, scoped input restoration and no indefinite suspension. **Stop** on unsupported host, unbounded wait, unsafe continue/exit or hook-policy violation. | Requires explicit owner/host and independent review clearance plus disposable game/profile approval. None granted. |
| 5 | Exact-artifact Q14/Q15 across claimed matrix. | Require artifact hashes match evidence; retain overlay lifecycle, device-loss and performance evidence; unsupported profiles reject. **Stop** on any mismatch, failed gate or unreviewed profile. | Requires S12 acceptance and explicit host/profile clearance; none granted. |

## Traceability and sources

- **B 02E/2805**: `MOTCHI_REFERENCE_B/evidence/poc/20261128-session-02e-fix/staged-loader-tests-2805.log` lines 16-41 (40 fixture-suite passes); `final-artifacts-2805.log` lines 16-41 (package checks); `game-regression-2805.log`; raw `game-regression-2805/{stable-01,beta-01,dev-01}.json` and corresponding `.stages.log`; `cleanup-final.log` lines 86-89. Record each file's SHA-256 in the evidence index; absent from this offline review.
- **B report claims**: `MOTCHI_REFERENCE_B/docs/poc/FINAL_REPORT.md` lines 31,65 (in-memory load and mutable QA paths); **[DOCUMENTED]**, not raw measurement.
- **B 02G only**: `docs/research/NATIVE_GAME_INTEGRATION_FINDINGS.md` and `docs/research/SOURCE_REPOSITORY_AUDIT.md` addendum, one unapproved live-process profile; not 02E/2805 evidence. **[DOCUMENTED]** NVIDIA details are scoped to that research run.
- Product requirements: `docs/OWNER_DECISIONS.md` OD-01/07/09/12; `docs/OPEN_DECISIONS.md`; `docs/architecture/decisions/ADR-007-startup.md`; ADR-004; `docs/sessions/S13-approved-game-host.md`; `docs/quality/TEST_STRATEGY.md` Q14/Q15; `AGENTS.md`.
- B source audit: `docs/research/SOURCE_REPOSITORY_AUDIT.md` B staged-runtime section and representative-evidence bullets. References remain read-only. This review grants no owner, host, game, environment or mechanism approval.
