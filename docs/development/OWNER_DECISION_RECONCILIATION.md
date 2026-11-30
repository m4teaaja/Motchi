# Owner decision reconciliation

The [binding owner decisions](../OWNER_DECISIONS.md) and [decision register](../OPEN_DECISIONS.md) govern the 2026-11-29 campaign. This reconciliation updates requirements and acceptance criteria. It records no new product qualification.

## Changed documents

| Path | Change | Decisions |
| --- | --- | --- |
| .github/pull_request_template.md | Require B provenance and notices for imports. | OD-06 |
| AGENTS.md | Set bootstrap, runtime download, overlay, reuse, CT 600 and campaign Git boundaries. | OD-01/02/06/08/09/11/12, A/C |
| PLAN.md | Reconcile gates, work packages, release and integration, keeping scoped evidence. | OD-01–OD-12, A/B/C |
| client/runtime/model/NOTICE-A.md | Record the unchanged S03 provenance with the subsequent reuse authorization. | OD-06 |
| docs/architecture/ARCHITECTURE.md | Describe the current bootstrap, Discord/device flow, temporary staging, overlay ownership and target coverage. | OD-01/02/03/04/05/07/09/10/12 |
| docs/architecture/COMPONENT_MIGRATION.md | Authorize reviewed first-party reuse and reconcile startup, identity and staging destinations. | OD-01/03/05/06/12 |
| docs/architecture/decisions/ADR-001-language.md | Amend engineering defaults, reuse and temporary process boundary. | OD-01/06/10 |
| docs/architecture/decisions/ADR-002-renderer.md | Amend profile targets and independent overlay lifecycle. | OD-07/09 |
| docs/architecture/decisions/ADR-003-runtime.md | Amend session-owned overlay and unified ABI requirements. | OD-09/10 |
| docs/architecture/decisions/ADR-004-loader.md | Amend verified temporary staging, fresh delivery and concrete startup gate. | OD-01/05/12 |
| docs/architecture/decisions/ADR-005-release.md | Amend signing, promotion authority and release-state separation. | OD-01/08/11/12 |
| docs/architecture/decisions/ADR-006-backend.md | Supersede password and optional-cache proposals with Discord/device, role and Remember Me policy. | OD-02/03/04/05/12 |
| docs/architecture/decisions/ADR-007-startup.md | Record binding footprint, supported flow, three-action recovery and unresolved gates. | OD-01/03/05/09/12 |
| docs/development/GIT_WORKFLOW.md | Set reviewed final merge condition, healthy-main verification and branch cleanup. | A/C |
| docs/development/RELEASE_WORKFLOW.md | Set eligible Dev checks, owner-only Beta/Stable and CT 600 exclusion from public distribution. | OD-02/08/11, A |
| docs/development/OWNER_DECISION_RECONCILIATION.md | Inventory edits, retained evidence and remaining technical work. | OD-01–OD-12, A/B/C |
| docs/quality/PERFORMANCE_BUDGETS.md | Measure fresh delivery and overlay lifetime, and restrict claims to tested profiles. | OD-01/03/07/09/12 |
| docs/quality/TEST_STRATEGY.md | Add Discord/device, role, recovery, fresh download, overlay and platform acceptance and retain technical gates. | OD-01/02/03/04/05/07/08/09/11/12, B |
| docs/research/NATIVE_GAME_INTEGRATION_FINDINGS.md | Refresh decision references and retain one-profile research evidence. | OD-01/06/07/09 |
| docs/research/SOURCE_REPOSITORY_AUDIT.md | Record first-party reuse authorization and per-file provenance and license controls. | OD-06 |
| docs/security/THREAT_MODEL.md | Reconcile first trust, device and release authority, recovery, restricted infrastructure and runtime staging. | OD-01/02/03/04/05/08/11/12 |
| docs/sessions/S00-foundation.md | Clarify temporary bootstrap, fresh download and contract stewardship. | OD-01/12 |
| docs/sessions/S01-clickgui.md | Assign pixel and capture technical acceptance and independent review. | B |
| docs/sessions/S02-renderer.md | Require diagnostic overlay lifecycle coverage. | OD-09 |
| docs/sessions/S04-standalone-host.md | Require scoped host lifecycle coverage independent of ClickGUI. | OD-09 |
| docs/sessions/S05-release-trust.md | Separate trust-state placement and enrollment from runtime bytes. | OD-01/08/12 |
| docs/sessions/S06-provision-helper.md | Require fresh verified startup, device checks and temporary cleanup tests. | OD-03/04/05/12 |
| docs/sessions/S07-identity-service.md | Define Discord, registered device, role, Remember Me, admin and CT 600 acceptance. | OD-02/03/04/05/12 |
| docs/sessions/S08-startup-ux.md | Specify accessible Discord flow and three bounded error actions. | OD-03/04/05 |
| docs/sessions/S09-standalone-integration.md | Add composed device, role, recoverable error, download and overlay checks. | OD-03/04/05/09/12 |
| docs/sessions/S10-performance.md | Add diagnostic lifecycle and evidence-scoped supported profile measurements. | OD-01/07/09 |
| docs/sessions/S11-release-operations.md | Use assigned CT 600 scope, qualify eligible Dev and enforce owner-only promotion. | OD-02/08/11 |
| docs/sessions/S12-independent-review.md | Check all new acceptance evidence and preserve blocked gate scopes. | OD-01–OD-12 |
| docs/sessions/S13-approved-game-host.md | Specify complete supported flow, review, matrices, safe resume and abort. | OD-01/03/04/05/07/09/12 |
| docs/sessions/S14-production-decision.md | Limit work to readiness, evidence and owner-only release decisions. | OD-01/02/08/11/12, A |
| docs/sessions/SESSION_INDEX.md | Update campaign sequencing, dependencies and owner acceptance summaries. | OD-01/02/03/04/05/06/07/08/09/11/12, A/B |

## Statements retained intentionally

- ADR-007’s historical JDWP argument, zero-write footprint and failed initial trust assessment preserve the Stage 0 evidence. The amendment governs the current footprint. Canonical Stage 0/G2 and canonical G4 are BLOCKED / NO-GO, reference G3/G4 are BLOCKED and production distribution is NO-GO.
- Earlier ADR alternatives for local passwords, optional remembered sessions, persistent executable reuse and reference B rights remain in the historical decision text. The dated amendments identify their binding replacements.
- Source audit and 02G evidence retain the observed KDF, legacy cache, recorded CT 600 use, scoped 02G results and excluded research harness. OD-06 changes reuse authorization. It provides no new host, release or test evidence.
- PLAN retains scoped PASS, BLOCKED and NOT_RUN outcomes already recorded. The new criteria require separate qualifying evidence.
- The owner decision source and register, lead-owned status/report/handoff files, session handoffs, contracts, code, build files and CI were left outside the edit scope. Contract wording or schemas that predate these decisions need the normal steward and consumer process before implementation relies on changed interfaces.

## Verification

`go run ./build/ci/foundation/foundationcheck paths` and `go run ./build/ci/foundation/foundationcheck deps` passed with zero violations. The changed Markdown files also passed strict UTF-8, mojibake, absolute workstation-path, relative link and heading-anchor checks.

## New architectural questions

None require escalation. S13 owns proof of the supported bootstrap and bounded unattended failure outcome. S05–S08 own design and review of secure trust and device state within the approved footprint. Production key-management prerequisites remain open under OD-08.
