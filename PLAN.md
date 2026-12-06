# Motchi master development plan

**Baseline · P00 · 2026-11-28.** Proceed with bounded product engineering. Canonical Stage 0/G2 and canonical G4 remain **BLOCKED / NO-GO**. Research reference G3/G4 remain **BLOCKED**. Production distribution remains **NO-GO**. P00 owns planning and the initial private GitHub publication. Product implementation starts in S00.

The initial supported engineering envelope is a Motchi-owned Windows 11 x64 host. OD-07 targets Windows 10 and 11 x64, Minecraft 26.3, Java 25, common launchers, NVIDIA/AMD/Intel, windowed and borderless fullscreen, multiple monitors and DPI scaling. Exclusive fullscreen is optional if reliably achievable. Linux and macOS are out of scope. Claim only profiles with qualifying evidence. The campaign covers the Motchi foundation only, including bootstrap, temporary loader, backend, Discord/device authorization, signed provisioning, native runtime, overlay, ClickGUI, extensible module infrastructure and their evidence. Demo components and sampled FPS exercise the infrastructure. Concrete gameplay modules, additional platforms and unrelated features are out of scope. The client uses C++20 and D3D12/DirectComposition. A short-lived Go helper and native shell exercise transport-neutral provisioning in the standalone development and QA lane. The Go service owns identity, entitlement and delivery. The supported bootstrap remains technically unresolved. OD-12 requires fresh runtime download on every authorized startup, no persistent runtime cache and temporary-file cleanup. Start in-process native runtime contracts with a statically linked, signed owned runtime executable in the testing lane. See [architecture](docs/architecture/ARCHITECTURE.md), [migration matrix](docs/architecture/COMPONENT_MIGRATION.md), [source audit](docs/research/SOURCE_REPOSITORY_AUDIT.md) and [open decisions](docs/OPEN_DECISIONS.md).

## Gates and critical path

The [binding owner decisions](docs/OWNER_DECISIONS.md) supersede the P00 footprint. Under [ADR-007’s amendment](docs/architecture/decisions/ADR-007-startup.md#amendment-2026-11-29), OD-01 requires one JVM argument, normal launcher startup, no permanent installation and no additional end-user setup. Temporary loaders, executables, runtime files and processes are permitted. OD-01 is decided but technically unresolved. Review existing proofs of concept, demonstrate the complete secure supported startup and verify native provisioning with independent host/security review. Canonical Stage 0/G2 and canonical G4 remain BLOCKED / NO-GO. The standalone shell, helper and executable remain development/QA adapters. Keep provisioning transport-neutral.

**Native integration research · 2026-11-29.** Reference B Session 02G answered the outstanding native integration questions within one research profile and an unapproved research harness. Verified in that scope:

- A's audited D3D12/DComp renderer runs inside the Minecraft 26.3 process.
- Game camera, viewport and frame data can be read on the render thread.
- World-to-screen alignment holds in windowed, resized and borderless modes.
- Stop before window destruction, idle-confirmed GPU release, restart and world reload all work, with normal exit.
- Indicative frame-time cost is small.

Not verified: exclusive-fullscreen alignment of moving content, in-game device-loss recovery, and projection including view bobbing. These and the lifecycle rules (no module unload while threads or callbacks are active, non-reentrant host events) are carried into existing work packages GFX-02, HOST-01/02 and HOST-03 and into ADR-002/003/004. **Verified native provisioning and canonical Stage 0 remain unresolved.** Native provisioning proceeds only through the product's S05/S06 path and an independently reviewed supported load boundary documented in an ADR-004 amendment, never by extending B's research bootstrap. No phase, session or gate changes. [Findings](docs/research/NATIVE_GAME_INTEGRATION_FINDINGS.md)

```mermaid
flowchart LR
  F["P0 S00 · contracts + build"] --> UI["P1 S01–S04 · native runtime"]
  F --> L["P2 S05–S06 · release trust + loader"]
  F --> B["P3 S07 · service"]
  F --> U["P4 S08 · startup shell"]
  UI --> I["P5 S09 · signed standalone slice"]
  L --> I
  B --> I
  U --> I
  I --> M["P6 S10 · performance + lifecycle"]
  I --> R["P7 S11 · release + operations"]
  M --> V["P7 S12 · independent acceptance"]
  R --> V
  V --> G["P8 S13 · approved game adapter and exact-artifact QA"]
  O["Complete supported bootstrap proof + independent review"] --> G
  G --> D["P8 S14 · production decision"]
  V --> D
```

Execution critical path runs from S00 through the longest foundation branch to S09, then through S10/S11, S12, S13 and S14. The supported bootstrap demonstration and independent review gate S13 acceptance. S05–S12 proceed within approved scopes and documented dependencies. Contract stubs let work use frozen fixtures before composed integration. Run one active agent by default in a fresh session and separate worktree for each assigned prompt. Do not auto-resume work or delegate; temporary parallelism requires explicit owner authorization and bounded, non-overlapping ownership. Benchmark baseline capture starts in S01/S02. Product staging work remains within the authorized isolated lane. CT 600 hosts backend and required services for development and test under OD-02, with portable configuration and secrets outside the repository. Public production distribution from CT 600 is prohibited. Preserve existing research services and Funnel outside the assigned development scope.

## Repository and release policy

Develop from private [m4teaaja/Motchi](https://github.com/m4teaaja/Motchi) on the assigned short-lived branch in a separate worktree, starting from the approved SHA. Verify repository-local owner identity before editing. Keep changes atomic, update plan progress through the steward and record the handoff. Push only the assigned branch and prepare a PR or documented integration handoff; do not merge to `main` or an existing integration branch. Authorized maintainers apply independent review and green CI checks on the reviewed SHA. S00 implements GitHub Actions, secret/dependency CI, and the build/evidence contract. [Git workflow](docs/development/GIT_WORKFLOW.md) · [GitHub setup](docs/development/GITHUB_SETUP.md)

Stable, Beta and Dev are signed release assignments of one codebase. Eligible reviewed campaign artifacts can publish automatically to isolated Dev after checks, publisher qualification and environment approval. Only the owner promotes and publishes Beta and Stable using the same verified artifact bytes. Use immutable build identity, source tags, exact test evidence and distinct channel promotion ordinals. S11 qualifies promotion and recovery. Production authorization remains in S14. [Release workflow](docs/development/RELEASE_WORKFLOW.md)

## Progress dashboard

| Phase | Status | Exit evidence and dependency |
| --- | --- | --- |
| P0 | PARTIAL · 2026-11-30 | Startup/Pipe V2 + HTTP V2 accepted for owned standalone QA after six Sol passes and five independent reviews (final ACCEPT WITH EDITS; P2 edits applied); merged `ac563b2` and `77b6767`, CI #31/#33 green, 679 Go contract tests; V1 bytes frozen. Live browser/provider qualification NOT_RUN. Go CI now discovers/tests every module via `build/ci/foundation/go-modules.txt` (`8a50b09`, CI #30 green). Remaining: consumer alignment and sign-off; final merge follows campaign acceptance gates. |
| P1 | IN_PROGRESS · 2026-11-29 | MOD-01/02 (S03, `75ee465`): typed settings, module registry, demo catalog, FPS Display from host samples only, scoped config/presets with atomic writes. Q06 PASS in unit/integration scope (CI run 46225831200); real-game FPS profile BLOCKED (OD-01). GFX-01/02 (S02, `19aa559`): D3D12/DirectComposition renderer and instance-owned overlay with bounded stop and quarantine; Q04 PASS on WARP and one RTX 4060 Ti (CI run 46271499904, hardware lane local), in-game and mixed-DPI lanes NOT_RUN or BLOCKED. UI-01/02 (S01, `164686e`): ClickGUI port from reference A with path+digest provenance, injected platform/clipboard interface, geometry equal to A and in-environment WARP pixel parity; CI #14 green; in-game lanes BLOCKED. HOST-01/02 (S04, `62a6ebf`): host-common facade and Motchi-owned standalone executable composing the runtime; stop fencing with quarantine on timeout, capture release that survives resize and overflow, CE-08..CE-10 pairing; CI #18 green; real-game, mixed-DPI, IME and fullscreen lanes BLOCKED/NOT_RUN. Order per lead decision LD-06. [S03 handoff](docs/handoffs/S03.md) · [S02 handoff](docs/handoffs/S02.md) · [S01 handoff](docs/handoffs/S01.md) |
| P2 | NOT_RUN | Strict Ed25519 candidate has 955-row primitive parity and 27 Go TUF-oracle cases. The S12 finding of Go-valid `.0000000000Z` expiry rejection remains historical at its reviewed revision. A permanent follow-up adds the named case to the 61-vector baseline; pinned Go/native differential execution **PASS** on 62 vectors, with byte-preserved signature and full result/state parity. Sol independently reviewed the corrected evidence at feature head `20c3452216a167820657c3ecafefa73828884fcf` as **REVIEWED_PASS**; the same test source is integrated in candidate commit `0e9d964`. Native provider qualification/cutover remains **BLOCKED**; exact-candidate Q01/Q10/Q12, durable state, measured authorized-key work and signed signer/inventory preflight remain open. S06 helper-side Pipe V2 lifecycle component proposed in [PR #8](https://github.com/m4teaaja/Motchi/pull/8) at `e376168`; targeted native QA CTest **PASS (6/6)**. CI run [#95](https://github.com/m4teaaja/Motchi/actions/runs/47668771699) for implementation commit `e376168` **FAIL** at `foundation_pe_hardening_ship` (1/100 CTests) and `python-tests` (`test_case_collision_refused` diagnostic mismatch); independent review **PENDING**. No Q10/Q11 or P2 gate advancement. See [S09 handoff](docs/handoffs/S09.md), the [historical reconciliation](docs/quality/runs/standalone/S09-EVIDENCE-RECONCILIATION.md), and the [consolidation manifest](docs/handoffs/S00-CONSOLIDATION.md). |
| P3 | NOT_RUN | Local authorized service, concurrent identity and overload gates, F-01 closed |
| P4 | NOT_RUN | One accessible cancellation-ready startup surface |
| P5 | NOT_RUN | S06/S07/S08 composition and S09a acceptance remain incomplete. The native compatibility slice does not qualify P5. No native TUF provider or authorized pinned inventory is qualified; full S09 matrix and exact-candidate Q01/Q10/Q12 remain NOT_RUN/BLOCKED as scoped in the handoff. |
| P6 | NOT_RUN for standalone, BLOCKED for approved game | Recorded resource and tail analysis with acknowledged owner budgets |
| P7 | NOT_RUN for isolated evidence | Reproducible isolated candidate, promotion/recovery and independent findings |
| P8 | BLOCKED | S13a Sol review REWORK; revised draft `77fbdb5` awaits final Sol review and lists five decisive experiments. OD-01 remains technically unresolved. S13 remains gated on S13a result, approved host, independent review and exact-artifact game acceptance. S14 needs production evidence and owner-only publication decisions. B 02G remains research evidence for one profile |

Use [Q01–Q16](docs/quality/TEST_STRATEGY.md) for pass criteria and [session prompts](docs/sessions/SESSION_INDEX.md) for file-level ownership. Each work package has a single primary owner. A gate is evidence-bound to artifact hash, scope and capabilities. A phase can end with independent work complete and an explicit blocked outcome. Do not report an unrun acceptance as complete.

## P0 · Product foundation

**Prerequisite** · This planning baseline. **Rollback** · Revert unconsumed contract/build changes in the product branch. After adoption use versioned amendments and compatibility tests. **Exit** · Contract and clean build checks pass and downstream owners sign off. Native migration is blocked on contract and source notice availability.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| FND-01 · S00 | Own Runtime V1 C header, transport-neutral provisioning state/data contract with a dev pipe binding, HTTP OpenAPI, compatibility/custom target schema, artifact/evidence schema, ownership/dependency policy and fixtures. Design from A `host/abi.h` and B `DemoRuntime`, `Backend`, `HostInfo` and `API.md`. Freeze bounds, errors, capability semantics, cancellation and mock examples. Q01, Q12 dependency direction and mixed-version golden tests. Capture evidence of profile restrictions, imported file license and exact source identity. |
| FND-02 · S00 | Establish explicit C++20 CMake/Ninja MSVC and pinned Windows SDK/FXC, Go modules/sums/toolchain and isolated test outputs. Record resolved toolchain build IDs/digests from authorized runners. A's archive identifies MSVC compiler 19.44.35230.0, Windows SDK/FXC 10.0.26100.0, CMake 3.31.6-msvc6 and Ninja as a migration baseline. S00 chooses and locks exact patched product versions and Ninja/Go identities rather than inferring them from generated files. Build on Win11 and Linux from clean checkout, compile headers as C/C++ and Go fixtures, keep shell/runtime/helper/service build-graph boundaries. Adopt A hardening and smoke workflow, excluding legacy JVM entry and test hooks. Implement GitHub Actions for PR and main, pinned actions and secret scanning, named aggregate checks, dependency monitoring and fail-closed fixture exclusions. Verify passing/failing CI on test PRs. Keep deployment and signing credentials out of PR jobs, keep production paths disabled and coordinate maintainer review. Adopt GitHub workflow, review and QA templates. |

## P1 · Native runtime and visual foundation

**Prerequisite** · FND-01/02. **Parallel** · S01 UI, S02 renderer and S03 model on frozen public seams. S04 integrates named artifacts. **Rollback** · Independently revert leaf migrations or revert composition wiring to registered fixture state. Preserve config originals. **Exit** · Q01–Q06 on the native host and reviewed screenshot/geometry baselines. Unresolved GPU ownership, capture or persistent-data bugs block signed integration.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| UI-01 · S01 | Capture A geometry and matched visual/animation baselines. Migrate theme, widgets, ClickGUI, cached layers and draw API usage per matrix. Layout and golden tests cover each control, exact constants and clipping. S01 agents own capture profile, pixel evidence, corrections and technical acceptance with independent review under decision B. |
| UI-02 · S01 | Prove focus and moving/animated hit testing, tooltips, search, scrolling and nested groups. Both DPI and accent reflow/invalidation assertions, selection, keybind and preview/commit retained. Q02, Q05. |
| GFX-01 · S02 | Migrate A D3D12/DComp, shaders, atlas and draw list. Verify batch count, timestamp bounds and no waits/allocations after warmup on controlled fixed geometry. Preserve normal capture visibility. |
| GFX-02 · S02 | Instance-owned overlay, scheduling, fence/device handling, DPI/focus/resize, bounded failure/quiescence and isolated test instrumentation. Prove one resource owner and no destruction of live GPU resources. The overlay window ignores external `WM_CLOSE` and is never the process main window. Device-loss, fence-timeout and OOM recovery are qualified here and repeated in game under HOST-03. Q04 and Q15 standalone, including overlay lifetime independent of ClickGUI visibility and the OD-09 diagnostic matrix. |
| MOD-01 · S03 | Migrate native settings, module/notifications and harmless demo catalog. Port B FPS behavior using optional host samples. Verify no bogus overlay FPS display, test invalid sample and update cadence. |
| MOD-02 · S03 | Migrate A config/presets with native IDs, stable schemas, trusted paths, atomic writes and backup/import. Import only copies user opted into. Future schema preserved read-only, config isolated from trust state. Q06. |
| HOST-01 · S04 | Compose signed-artifact target as a standalone native executable with Runtime V1, safe focus/input owner, normal Windows visibility and testable runtime readiness/shutdown. Use A router behavior and B late-close intent. |
| HOST-02 · S04 | Test races, duplicate starts, capture/cursor failure, queue overflow, key up pairing and UI teardown. Test nested (re-entrant) host frame events and confirm no module or runtime code is released while its threads or callbacks can run. Exercise optional timing/input facts via synthetic host. Record profiles and integration evidence. Q01, Q03–Q05. |

## P2 · Trust, release policy and provisioning

**Prerequisite** · P0. S05 establishes fixtures and API semantics. S06 may develop transport stubs early and combines only after S05 qualifies verifier/provider. **Rollback** · Keep trusted state monotonic and stop isolated activation. Revert source changes or forward-issue an approved isolated recovery target. **Exit** · Q10/Q11 pass in local fixture and exact-image handoff, with independent trust, no alternate production entry and typed errors. No P5 launch unless TOCTOU policy is qualified.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| REL-01 · S05 | Qualify official maintained Go TUF implementation for Ed25519, standard roles, Windows and immutable SHA-256 targets. Pin package and license. Prepare role- and environment-scoped public policy, signed fixtures, compatibility decisions and independent bundle approval semantics. Carry B pin/freshness and A exact-file regression intent. Test wrong roots, signature/role, mixed metadata, replay, expiry and key rotation. |
| REL-02 · S05 | Specify transport-neutral release-policy checks and a restricted standalone trust-state adapter with public signed schema. Keep production trust-state placement open under OD-01/08 and separate from runtime bytes under OD-12. Dual-run concurrency, atomic/corrupt state, clock guard, one-time enrollment, older bundle and drift cases. Design journal-backed publication and forward-issue policy with operations owner. |
| PRV-01 · S06 | Development helper implements the transport-neutral contract with one HTTPS owner and bounded versioned pipe, no redirects, size/deadline checks, cancellation and typed statuses. Authenticate, list entitlements, fetch compatible signed metadata/target, validate same origin and exact payload, revoke/clear secrets on failed or cancelled startup. Q10/Q11 including malformed frames and test-only negative TLS. |
| PRV-02 · S06 | Adopt fixed artifact kind, copy and commit verified content and trust floors, safe path/handle and TOCTOU proof against mutation and concurrent startup in standalone lane. Native shell common platform slice has a restricted launch consumer interface owned by S06 and delegated in S08. Prove no executable before verification, fail-closed file checks, bounded reaping and temporary file cleanup. Prove current authorization, fresh download and signed metadata validation on every authorized startup, with no persistent runtime cache. No ship gate with mutable bytes uncertainty. |

## P3 · Product service

**Prerequisite** · FND-01 HTTP/data contract. Isolated network, test root and DB. Work in parallel with P1/P2/P4. **Rollback** · Revert isolated inactive deployment and reconcile under migration policy. Avoid restoring grants or sessions older than revocations. Service availability failure blocks product staging. **Exit** · Q07–Q09 and controlled any-channel retrieval/denial with request IDs.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| SVC-01 · S07 | Go/PostgreSQL identity, device, session and audit state. Discord authentication, server-side membership and hierarchical roles, one HWID-bound device with a secure revocable credential and audited admin-only resets. Server-managed device-bound Remember Me, short-lived digest-backed sessions and transactional issuance/expiry/revocation/caps. Recheck current entitlement at startup and on protected binary requests. Keep secrets out of logs. |
| SVC-02 · S07 | Fix F-01 with side-effect-free rejected per-key attempts and atomic shared/account reservations, exact unstarted refund and fair isolation across sources and accounts. Preserve RUN-NEW-1 isolation for bounded Discord/device verification and other work. Prove in one-CPU test and scale conditions. Qualify independent RUN-NEW-3 HTTP limits and proxy/application parser coverage. |
| SVC-03 · S07 | Enforce the OD-04 role matrix server-side. Customer gets Stable, Beta Tester adds Beta, Developer and Admin add Dev. Authorized delivery keyed to immutable current inventory, explicit metadata visibility policy and bounded streams/query/path. Define account-disabled, entitlement-withdrawn, session-revoked and previously accepted artifact behavior. Audit invalid/malformed/denied/approved cases and no leak, verify DB migration/compatibility. |

## P4 · Startup experience

**Prerequisite** · P0 startup states and fixture schemas. Develop against typed fixtures until S06/S07 finish. **Rollback** · Revert UI wiring and retain typed controller tests. Never revert to generic visible QA progress windows. **Exit** · Single-window flow plus accessibility, release of owned secrets and close/retry race cases.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| UX-01 · S08 | Themed native Win32 startup using standard accessible controls for Discord/device flow, authorized build selection, status, byte progress and redacted errors. Recoverable errors have exactly Retry, Continue without Motchi and Exit. Design and test bounded JVM suspension, including unattended error paths. Keyboard, tab/focus, enter/escape, screen reader, high DPI, IME and high contrast. Final brand artwork later. |
| UX-02 · S08 | Implement serialized generation/cancel/retry/close controller to S06 launch interface and fixture transport. Auth worker/input safe callbacks. Wipe owned credential buffers and prove log/argv/env absence. Prove server-managed Remember Me tied to the enrolled device and current permission checks, with protected credential handling and independent review. Q01, Q03, Q11. |

## P5 · Signed standalone integration

**Prerequisite** · P1–P4 exit and one approved local fixture scope. **Rollback** · Stop owned processes, reset disposable fixtures and retain collected evidence. **Exit** · Q01–Q12 subset composed into repeatable green sign-in → authorized signed target → ready ClickGUI/FPS → clean stop, including denied/tampered/cancelled paths.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| INT-01 · S09 | Assemble exact product-equivalent native/Go standalone artifacts and disposable DB/TLS/TUF environment. Stable positive/negative first, then Beta/Dev. Exercise one verified immutable target and signed metadata path per lane. Compare expected statuses, phases and no-exec counters. |
| INT-02 · S09 | Roll out cancellation and failure matrix (wrong trust/type/TLS, short/corrupt/stalled download, process failure, concurrency, stop-once). Run the OD-09 overlay matrix and test 30 startup/shutdown races, no active stale publication, quarantine hung test child and retain evidence map. Block performance/release trial on any trust failure. |

## P6 · Performance and reliability

**Prerequisite** · P5 standalone candidate and owner-reviewed measurement environment. Game lane awaits P8. **Rollback** · Revert each change not supported by paired evidence, preserve sample provenance. **Exit** · Scope-specific Q03, Q04, Q15 pass or owner-approved remediation plan with held distribution. Respect [proposed budgets](docs/quality/PERFORMANCE_BUDGETS.md).

| Work package | Deliverables, source and acceptance |
| --- | --- |
| PERF-01 · S10 | Production-equivalent standalone paired scenarios, external instrumentation and raw evidence. Reproduce idle, diagnostic rendering with ClickGUI closed, static GUI, active settings/animation, memory/time, shutdown and repeat-start baselines against the OD-09 matrix. Analyze sample, inspect measured cause before tuning and record regression threshold decisions. |
| PERF-02 · S10 | Controlled warm/cold standalone lanes, long-run and staged workload. Add game protocol and fixtures without touching primary installations. Mark blocked game measurements accurately. Propose budgets and diagnose residual resource slopes before P7 acceptance. |

## P7 · Release engineering, staging operations and independent review

**Prerequisite** · P5 for parallel release/ops, P6 evidence for independent review. **Rollback** · Stop traffic, freeze signing, resume verified environment from transactional journal or authorized forward release. No signer or installer rollout to production. **Exit** · Q10–Q13 and staging-scope Q16 evidence available. Independently review findings and retain blockers.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| BLD-01 · S11 | Reproducible Debug/Release and QA packaging from locked clean runners. Require exact compiler/SDK/FXC/CMake/Ninja/Go/PostgreSQL and deployment dependency versions with source + digest manifests. Two unsigned builds compare canonical manifests and exempt documented timestamped signing metadata/PDB paths only under an ADR. Hermetic network-off build after material fetch. Static analysis, sanitizer/synthetic faults where supported, dependency vulnerability scan, license notices, SPDX/CycloneDX SBOM and provenance attestation. |
| BLD-02 · S11 | CI gates contract/type, unit, GPU fixture, service/adversarial integration, binary hardening/import/exports, module dependency graph, allowlisted package paths and reproducibility. Verify final exact signed package using independent verifier and test every rejection class. Scan archive/nested binaries/source paths for credentials, fixture keys/anchors, QA/hook/resolver/bench instrumentation, legacy exports and research domains. No private keys, fixtures, probes, mocks, build dumps, game assets or arbitrary execution functionality. |
| OPS-01 · S11 | Versioned local/test/staging provisioning for CT 600 under OD-02, portable isolated template, service IDs, TLS, least privilege, DB migrations, ingress/resource quotas, request alerts and protected secrets, backups and isolated restore. Pin approved inventory and atomically publish normalized release metadata last; startup reconcile closes crash windows. Exercise isolated automatic eligible Dev publication, isolated Beta/Stable verification and rejection tests with fixture roles and exact same bytes, signed channel assignments and authorized forward rollback, plus recovery failpoints and restore after revocations. Verify immutable CI/build/evidence/approval audit linkage. |
| REV-01 · S12 | Reviewer independent from S00–S11 authors. Reconcile scoped Q evidence, inspect actual packages and compare findings F-01 through F-07 and required RUN/SEC tests. Re-run allowed isolated checks independently, record dispositions by finding and artifact. Block or reopen phase for any red gate. Review records describe the open Stage 0 technical gate, supported host review and production prerequisites. |

## P8 · Approved host and production readiness

**Prerequisite** · REV-01 and per-file source/license compliance. S13 acceptance is blocked pending complete supported bootstrap proof, independently reviewed host boundary and verified native provisioning under OD-01. **Rollback** · Disable the integration path without touching primary installation. Pause distribution, revoke compromised roles/sessions and use approved forward issue as needed. **Exit** · All owner and independent gate approvals, signed production release candidate approved for the named scope. Distribution requires separate explicit authorization.

| Work package | Deliverables, source and acceptance |
| --- | --- |
| HOST-03 · S13 | On approved interface only, build version-specific capability profile and approved adapter. Q14 on approved disposable QA profiles covering OD-07 with per-profile evidence, plus the OD-09 overlay matrix and OD-05 bounded resume/abort paths, phases/trust, idle accounting RUN-NEW-2, visual/resize/fullscreen, initialization fault, capture, shutdown and mixed DPI. Profile rejects unsupported scope. Run Q15 approved game budgets and repeat final-artifact lifecycle. Carry the B 02G requirements: non-reentrant frame and surface delivery during world load, save and disconnect; stop before the host window is destroyed; no module unload while active; in-game device-loss recovery; exclusive fullscreen scored separately with frame-accurate capture; full presented projection (bobbing, hurt tilt, nausea) for any world-aligned content; per-lane AFK and focus settings; verified native provisioning of the module through the P2 path under the ADR-004 amendment. |
| PROD-01 · S14 | Re-review final artifacts after any relevant code/host/infra change. Hygiene, approved first-execution trust and update boundary consistent with the canonical footprint or explicitly authorized changes, provenance, production key custody/rotation, documented production prerequisites (hosting, domains and public distribution outside this campaign, CT 600 ineligible), privacy, monitoring, restore, compatibility and performance proofs. Record readiness and the owner-only Beta/Stable decisions when available. Distribution remains NO-GO until evidence and explicit owner authorization. Retain distinct canonical and reference gate states. |

### Early S13 preparation (owner decision 2026-12-05)

Preparatory and independent S13 work runs in parallel with S09–S12. S09 stays on the critical path. This changes when work may be written, not what may be accepted: HOST-03 acceptance, Q14/Q15, canonical G2/G4 and every security gate keep their status. No temporary DEV-BOOTSTRAP architecture, no game hooks, no real-game run. At most two implementing agents at once; reviews are independent.

| Package | Implementation | Scope and location | State |
| --- | --- | --- | --- |
| S13-A host input translation | Allowed now | SDL3 key, button, pointer, wheel and text facts to Runtime V1 events; pure code in `client/host/common/`, tests in `tests/unit/host_input/` | DONE 2026-12-05 (`c92e4c6`, independent review SIGN-OFF); not exercised with SDL3 or a game |
| S13-B host event gate and surface tracking | Allowed now | Non-reentrant frame and surface delivery during nested frames (world load, save, disconnect), surface identity and generation, framebuffer tolerance, minimize, DPI and focus, stop before window destruction, no unload while active; synthetic game-host tests; builds on `host.common` | IN_INTEGRATION: narrowed gate signed off and in the integration candidate; synthetic evidence only, not on `main` ([S13 handoff](docs/handoffs/S13.md)) |
| S13-C host timing and activity facts | Allowed now, after S13-B | Host-supplied (not synthetic) frame samples and an activity signal when the UI consumes input (RUN-NEW-2), as host-neutral ports | NOT_STARTED; waits for S13-B and the host interface decision  |
| S13-D compatibility and evidence matrix | Allowed now | OD-07 matrix as data with a checker that claims support only with exact-artifact evidence; `tests/game-qa/approved-host/` | DONE 2026-12-05 (`c76ec26`, independent review SIGN-OFF); 86 tests; no support claim, launcher versions still unrecorded |
| Minecraft adapter, game profile, real-game tests | **Blocked** | `client/host/minecraft/` (blocked by `build/ci/foundation/policy.json`), a Runtime V1 game profile (IDs from `0x1000`), in-process native loading (ADR-004 amendment) and Q14/Q15 need an approved, independently reviewed host interface | BLOCKED, OD-01 |
| Trusted single-argument first entry | **Unresolved** | See the prerequisites in the [S13 handoff](docs/handoffs/S13.md); no known route meets OD-01 as written | BLOCKED, OD-01 |

## Recording progress

Each session appends its own handoff with work package and Q IDs, exact changed paths and artifact digests, reproducible commands, scoped PASS/FAIL/BLOCKED/NOT_RUN, short output/evidence pointers, known defects, dependency and owner decisions, rollback and next action. The plan steward updates this dashboard after reviewing handoff and evidence. A finding that would alter trust, contract or supported host needs an ADR amendment with affected owners. [Agent rules](AGENTS.md) · [Session index](docs/sessions/SESSION_INDEX.md)
