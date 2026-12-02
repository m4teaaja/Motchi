# S00–S09 evidence and branch reconciliation

**Date:** 2026-12-02 (Europe/Berlin)

**Documentation baseline:** `cf4a1be8981db4e8e7ef7da4241db8624d6432cf`
**Scope:** reconcile the named S09 native-TUF and strict-Ed25519 evidence, record its present limits, and correct documentation sequencing. This report does not change verifier code, frozen contracts, active release policy, deployment, or acceptance evidence.

## Current disposition

| Scope | Disposition | Basis |
| --- | --- | --- |
| Strict Ed25519 Go policy candidate | **PASS** for scoped Go implementation review; adoption and cutover remain **BLOCKED** | S00/S05 reviews are scoped **PASS** at `0010f308`; S11 is **BLOCKED** for cutover/release, and S12's Go finding is scoped to its exact reviewed SHA. The proposal remains inactive pending a steward-owned amendment, final-candidate review and updated contract goldens/tests. |
| Strict Ed25519 primitive comparison | **PASS** for 955 Go/native primitive decisions | Independently rerun by S12 against the pinned corpus. Primitive parity does not establish full TUF parity. |
| Native TUF differential | **FAIL** for complete Go equivalence | Independent S12 reproduced the named 60-vector subset, then found an additional signed timestamp accepted by Go and rejected by native. Keep the 60-case result as scoped **PASS** and preserve the separate mismatch as **FAIL**. |
| Native provider qualification and cutover | **BLOCKED** | Timestamp compatibility finding, unmeasured aggregate authorized-key work, incomplete strict graph negatives, in-memory-only native state, package qualification, and absent authorized signer/inventory preflight. ADR-005 continues to recommend Go TUF. |
| P2 acceptance | **NOT_RUN** | The individual candidate evidence does not meet the phase exit criteria. |
| P5 composed standalone acceptance | **NOT_RUN** | No complete signed startup/download/launch/service transaction was run by the cited independent native review. |
| Canonical game and distribution gates | **BLOCKED / NO-GO** as already recorded | These S09 records grant no host approval, game acceptance or distribution authority. |

The terms above follow the classifications in [TEST_STRATEGY](../../TEST_STRATEGY.md): an executable assertion that is violated is **FAIL**; a missing prerequisite or authority is **BLOCKED**; an unrun acceptance is **NOT_RUN**. A fixture-level pass does not upgrade a phase or shipping scope.

## Remote identity and ancestry

The configured remote was `https://github.com/m4teaaja/Motchi.git`. A read-only `git ls-remote origin` confirmed the named SHAs on the following remote refs before this worktree was created:

| Checkpoint | Verified remote ref | Parent | Relationship |
| --- | --- | --- | --- |
| `33a76e6429731d3050236afaaaae131c945f7f35` | `origin/integration/standalone-s09` | `08901e20b523a383e2c657496f185fb2793ba8fc` | Standalone integration checkpoint and common ancestor for the two evidence lines below. |
| `c0a2e3f67fbdf224ffea7e8ab3bdf52aa3e25122` | `origin/codex/s09-native-tuf-hardening` | `2780d3029439325b8218fe55c5d15808682e6112` | Native boundary-hardening checkpoint. Its history from `33a76e6` runs through `40e217a`, `6c10712`, `bc03d58`, `687523d`, `1c3bbdb`, `d4c8a74` and `2780d30`. |
| `cf4a1be8981db4e8e7ef7da4241db8624d6432cf` | `origin/codex/s09-native-tuf-independent-review` | `c0a2e3f67fbdf224ffea7e8ab3bdf52aa3e25122` | Assigned base; adds the independent native qualification record to the hardening line. |
| `dde44fec06b4807e04734082b3690ae5eca58e4b` | `origin/codex/s09-strict-ed25519` | `a6bb68ccae06bf140aa4fd469c9cc068f57898b4` | Separate strict-policy line. It is not descended from `cf4a1be`; the two lines have merge base `33a76e6`. |

The strict line from the common ancestor records, in order, the strict Go admission implementation (`f467a57`), proposal and renewal language (`6c2f15f`, `4081c8d`), scoped consumer reviews (`ef191f3`, `898b91f`, `f420258`), a positive disposable higher-ordinal authoring regression (`34daf70`), and S12 review records (`a6bb68c`, `dde44fe`). The consumer reviews inspected source at `0010f3083a253789f84210bc08d7a067c53ea16d`, not the later final strict branch head.

Relevant tree differences are not a merge instruction:

- `c0a2e3f..cf4a1be` changes one file: it adds `docs/quality/runs/standalone/S09-S12-NATIVE-TUF-INDEPENDENT-QUALIFICATION.md` (109 lines). No verifier code changed in the independent-review commit.
- `33a76e6..dde44fe` adds/updates the strict Go verifier and authoring policy, dependencies, tests, proposal, ADR wording, handoff and review records. It includes a test-only positive Dev authoring/service activation regression. The strict branch also removes inherited native TUF test-only source and run reports from its tree.
- A direct tree comparison of `cf4a1be` with `dde44fe` therefore shows extensive native-file deletions and other unrelated differences because the branches diverged. Do not merge or cherry-pick the strict branch wholesale onto the native-hardening line. Integrate reviewed scoped changes through their owning sessions after reconciliation.

## Evidence and historical finding dispositions

### Native TUF line

The older prefix review independently found four Go/native envelope mismatches: duplicate authorized signature ID, duplicate unauthorized ID, malformed unauthorized signature entry, and unsupported signed `spec_version`. The later native hardening handoff reports a 60-vector Go/native file and stdin comparison, eight in-memory state fixtures, scoped Go tests and vet as **PASS**. The independent S12 record at `cf4a1be` re-ran the 60 vectors and state suite, checked the strict primitive corpus, and found the four earlier prefix cases now rejected by native. Those are revision-bound reproduced results, not merely the implementation handoff's claims.

The same independent S12 review then added a temporary, signed timestamp lexical probe beyond the named 60 cases. A timestamp with the same instant expressed as `.0000000000Z` was accepted by Go's typed TUF verifier and rejected by native. The report classifies it as a Go-valid metadata compatibility/availability failure, not bad-signature acceptance. Therefore:

- The named 60-vector subset, eight state fixtures and 955 primitive rows remain scoped **PASS** results.
- Complete native/Go acceptance equivalence is **FAIL** until the timestamp discrepancy is fixed and independently rerun.
- Aggregate work over many authorized role keys has no measured Windows budget or explicit verification-work counter. The report calls this a qualification gap, not an observed unbounded loop or demonstrated denial of service.
- Native state remains in-memory. The state fixtures do not establish durable cross-process locking, crash/interruption recovery, corruption handling across restart, or protected monotonic floors.

### Strict Ed25519 line

The [proposal](../../../development/proposals/STRICT_ED25519_RELEASE_POLICY_PROPOSAL.md) remains a policy-only review candidate: exact-length canonical non-identity prime-order public keys; canonical non-identity prime-order signature R points; canonical S scalars; eligible signatures only count toward thresholds; duplicate public keys cannot multiply threshold contribution; and consecutive root rotation meets both old and new thresholds. At an accepted ordinal, top-level freshness can advance only while retaining exact channel-role identity, artifact identity, signed assignment companion and applicability expiry. A changed authenticated channel-role identity needs an authorized higher ordinal, higher channel-role version and a new signed assignment. No reset, floor reduction, skipped root version or implicit fallback is allowed.

The strict-line [S00 review](https://github.com/m4teaaja/Motchi/blob/0010f3083a253789f84210bc08d7a067c53ea16d/docs/quality/runs/standalone/S09-S00-STEWARD-REVIEW.md) is **PASS** for proposal/contract and CI-consumer consistency at `0010f308`; the [S05 review](https://github.com/m4teaaja/Motchi/blob/0010f3083a253789f84210bc08d7a067c53ea16d/docs/quality/runs/standalone/S09-S05-CONSUMER-REVIEW.md) is **PASS** for scoped Go-verifier compatibility; the [S11 review](https://github.com/m4teaaja/Motchi/blob/0010f3083a253789f84210bc08d7a067c53ea16d/docs/quality/runs/standalone/S09-S11-CONSUMER-REVIEW.md) is **BLOCKED** for cutover and release acceptance; and the [S12 review](https://github.com/m4teaaja/Motchi/blob/dde44fec06b4807e04734082b3690ae5eca58e4b/docs/quality/runs/standalone/S09-S12-INDEPENDENT-REVIEW.md) is **PASS** for its inspected Go policy scope while native prefix equivalence **FAIL** was separately confirmed. All reviewers keep adoption, active signer/inventory preflight and release acceptance open. Their findings do not activate the ADR amendment.

S05/S11 initially recorded the positive higher-ordinal channel-identity change as absent. Commit `34daf70` added a synthetic Dev/test authoring and two-disposable-activation regression. The independent S12 report at `cf4a1be` extracted the exact strict head `dde44fe` and reran that test successfully. This resolves the earlier *fixture-level positive-transition gap* only. It does not authenticate a real owner, qualify Beta/Stable approval, prove production inventory authority or establish provider cutover.

The strict-policy consumer reviews remain useful historical evidence, but they reviewed an earlier exact source SHA. The later independent review explicitly requires final combined-candidate reviews after the timestamp finding and regression are incorporated; previous approvals must not be extended to changed source or policy scope.

## Remaining compatibility, durability, package and operational gates

1. **Compatibility:** add a permanent signed differential vector for Go's accepted fractional timestamp normalization; correct the native parser/profile and rerun independent parity on the exact new source. Recheck canonical typed/extension values, time boundaries, hashes and role/link error behavior against the unchanged Go oracle.
2. **Cryptographic workload:** generate a signed graph with many authorized keys/signatures and measure worst-case verification on the supported Windows profile. Review any new admission cap or work-budget policy through S00 before changing profile acceptance.
3. **Whole-graph policy:** compare strict admission across every role, thresholds, malformed envelopes, consecutive root rotation, delegation, exact target, applicability and state-before/after side effects. The 955-row primitive corpus alone is not whole-graph evidence.
4. **Durability:** provide locked persistent state and independent corruption, concurrency, restart, interrupted-write, rollback and rejected-byte-preservation evidence. Preserve current state/floors during any proposed migration.
5. **Exact package:** qualify ABI and complete dependency graph, CFG/CET in the final image, reproducibility, SBOM/notices/provenance, fixture/test exclusion and exact-candidate Q01/Q10/Q12. The two test comparator PEs' image-level checks do not qualify a shipping package.
6. **Operations and authority:** exercise publication interruption and recovery in approved isolated staging, authenticate the actual signer/approval integration, and independently preflight the exact enrolled incumbent root, authorized role keys, consecutive successors and pinned signed inventory. No authorized signed inventory or signer set was available in the cited review.
7. **Composition:** run the complete exact-artifact S09 standalone transaction only after S04–S08 and trust/provider prerequisites qualify. The independent native review did not execute launch, service transaction or game acceptance.

## Current dependencies

| Session | Current relationship |
| --- | --- |
| S05 | Owns release verifier/provider, strict policy implementation, TUF compatibility, durable policy and signer migration evidence. Its signed fixtures are inputs to S06/S07. Provider substitution remains blocked. |
| S06 | Consumes the qualified S05 artifact/fixture policy in the launch handoff. Acceptance depends on S05 compatibility and safe exact-byte verification; it cannot treat this native test comparator as a provider. |
| S07 | Uses S05 signed fixtures and owns service authorization/inventory delivery. Composed delivery acceptance depends on S05 and service evidence; real owner approval and inventory binding remain distinct. |
| S09 | Depends on S04–S08 and exact staged artifacts. It composes and reruns the end-to-end matrix; current native differential evidence is not P5 acceptance. |
| S10 | Consumes the frozen S09 candidate for performance/reliability evidence; refreshes measurements if artifact identity changes. |
| S11 | Consumes the S09 candidate and S05 trust/identity model for reproducible packaging, supply chain, promotion and recovery. Final package evidence depends on resolved candidate inputs; no staging/production authority is implied. |
| S12 | Independently reviews exact S09–S11 revisions/artifacts. Existing S12 results are scoped to their cited SHAs; the final combined candidate requires its own independent review. |

## Documentation inconsistencies and corrections

- The baseline PLAN P2 row said native TUF differential was **NOT_RUN** and that S00/consumer review was still awaited. Later evidence includes a reproduced 60-case native comparison (with a separate parity **FAIL**) and scoped reviews at `0010f308`. The row is corrected to represent those results while leaving P2 **NOT_RUN** and provider qualification **BLOCKED**.
- The baseline ADR amendment and S09 handoff did not state the precise channel-role identity rule for same-ordinal freshness or reflect later scoped reviews. ADR-005 now records that rule and the reviews without changing its recommended Go provider, frozen contract or inactive proposal status. S09 links this revision-bound reconciliation; prior historical entries are preserved.
- PLAN, SESSION_INDEX and ORCHESTRATOR_HANDOFF had standing concurrent-agent guidance. They now say one active agent by default; only the owner may explicitly authorize bounded temporary parallelism with separate worktrees and non-overlapping ownership. Dependency tables no longer imply automatic concurrent dispatch.
- The strict branch and native-hardening branch are separate lines. The strict branch tree removes native test-only files inherited from the common ancestor; that diff must not be read as a disposition to delete the native evidence or as a safe whole-branch integration.
- Older S05/S11 notes that the positive higher-ordinal transition was untested are preserved as findings at their exact reviewed SHA. The later `34daf70` synthetic Dev/test regression and independent rerun supersede that narrow gap only, not the live authority or cutover blockers.

## Recommended integration order

1. Keep current provider and trust state on the reviewed Go TUF path; do not activate the strict proposal or native provider.
2. Assign S09/S05 the timestamp normalization compatibility case and measured authorized-key workload. Add differential coverage and close whole-graph strict admission negatives against the exact Go oracle.
3. Have S12 independently rerun the repaired native candidate and record the precise result. Keep durable state, signer preflight and package qualification as separate gates.
4. After the final policy/implementation candidate is stable, have S00 steward the proposed strict-policy amendment and updated goldens/contracts with final CI, S05, S11 and S12 consumer review. Preserve frozen v1 bytes until that process completes; keep ADR-005's Go-provider recommendation unless provider qualification separately succeeds.
5. Have S06 and S07 consume the accepted S05 fixtures/interfaces, then compose exact artifacts in S09. Run S10 and S11 against the frozen candidate in sequence by default; any parallelism needs explicit owner authorization and artifact refresh on change.
6. Have S12 review the final exact S09–S11 candidate and evidence. Only then may the plan steward evaluate phase status against exit criteria. No gate moves automatically from this report.

## Provenance and changed files

Evidence is attributed to the revision-bound implementation handoffs and independent S00/S05/S11/S12 records linked above. This reconciliation did not reproduce code or test results; it verified Git object/ref ancestry and reconciled the written evidence. No A/B source or production material was accessed or copied.

Documentation changed on the assigned branch:

- `docs/quality/runs/standalone/S09-EVIDENCE-RECONCILIATION.md` — this record.
- `docs/handoffs/S09.md` — pointer to current reconciliation; historical entries retained.
- `docs/architecture/decisions/ADR-005-release.md` — proposal-only clarifications; status remains inactive and Go TUF remains recommended.
- `PLAN.md` — P2 evidence description corrected; P2 and P5 statuses unchanged; one-agent orchestration guidance.
- `docs/sessions/SESSION_INDEX.md` — dependency/scheduling guidance aligned with the one-agent default.
- `docs/development/ORCHESTRATOR_HANDOFF.md` — superseded multi-agent default replaced with the owner-authorized exception rule.

This documentation does not qualify P5, provider substitution, production packaging, staging, game startup or distribution. No implementation tests were run for this documentation-only reconciliation.
