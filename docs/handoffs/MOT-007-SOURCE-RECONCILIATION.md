# MOT-007 source reconciliation handoff

**Date:** 2026-12-03

**Branch:** `codex/mot-007-source-reconciliation`

**Base:** `feature/S00-overnight-checkpoint` at `54ac431fd0206ef409ba46a23136ed10fd038de6`

**State:** IMPLEMENTED, pending independent review and exact-head CI. No integration or acceptance claimed.

## Result

Added [the current integration candidate snapshot](../development/INTEGRATION_CANDIDATE.md), which records the exact candidate selection, targeted branch ancestry, MOT-001–008 evidence, current draft PRs, and unchanged product gates. Marked the 2026-11-30 autonomous status document as historical without deleting or rewriting its recorded results.

The selected development baseline is `feature/S00-overnight-checkpoint` at `54ac431fd0206ef409ba46a23136ed10fd038de6`. It is only the coordinated review base. It is not accepted integration, release qualification, or a replacement for `main`. `origin/main` is `2371bd5e580bc34a10edc034de39a656cf02f1cf` and is divergent; no branch was merged or deleted.

## Verification

- Confirmed `origin/feature/S00-overnight-checkpoint` resolves to the exact base SHA.
- Checked ancestry for the prior consolidated candidate and integration refs, selected S02/S05/S09 predecessors, and later divergent S11/S13a/S00-S09 refs. Exact tips and classifications are in the snapshot.
- Read PLAN, owner/open decisions, session index, and Git workflow before editing. The snapshot explicitly leaves those binding decisions and gates unchanged.
- `git diff --check`: PASS before handoff addition; rerun before commit.
- Tests/build: NOT_RUN (documentation-only scope).

## Files and provenance

- `docs/development/INTEGRATION_CANDIDATE.md` — current reconciliation snapshot, independently authored from repository refs, PR records, CI run status, and existing handoffs.
- `docs/development/AUTONOMOUS_DEVELOPMENT_STATUS.md` — historical banner and pointer only; the 2026-11-30 body is retained.
- `docs/handoffs/MOT-007-SOURCE-RECONCILIATION.md` — this handoff.

No external source was copied. No credentials, production settings, reference repositories, or production artifacts were accessed.

## Risks, rollback, and next action

The status snapshot is time-bound; update it only when exact refs, PR heads, reviews, and CI evidence change. Historical handoffs remain scoped to their stated commits. Rollback is a normal revert of this documentation branch; it does not affect code or runtime state.

Next: inspect the complete outgoing diff and owner identity, commit and push only this assigned branch, then open a draft PR against the same candidate SHA for independent review and CI. Do not merge. Update the snapshot after exact-head workflow conclusions become available.

## Historical exact-head workflow snapshot · 2026-12-03

This snapshot records the first poll after PRs #1–#6 were opened. Its active-run wording is historical; later exact outcomes and PR #7 are recorded below.

The documentation branch was pushed as `1dcbbcfb9aea058f05e38400f0f904530a5fc551` and draft PR #4 was created against `54ac431`.

- MOT-002 PR #2 run `47167082530`: overall FAIL only at `foundation_pe_hardening`; the named WARP pacing regression passed on this exact head.
- MOT-004 PR #1 run `47165787875`, MOT-008 PR #3 run `47167084896`, and this documentation PR #4 run `47167795348`: overall FAIL only at `foundation_pe_hardening`.
- MOT-005/006 PR #5 run `47169046048`: Python job PASS; overall workflow was still active at the latest poll.
- MOT-003 PR #6 run `47169311979`: active at the latest poll.

The current snapshot is being updated with these outcomes. This update changes only status documentation; it does not mark any PR merged, integrated, accepted, or release-qualified. Next: commit and push the revised exact-head snapshot, record its resulting CI, and keep the open helper-hardening gate visible.

## Remote-branch sweep · 2026-12-03

Compared current `origin/*` tips with the candidate by ancestry and unique commit-range paths. The selected candidate remains coherent, but remote work is fragmented and several divergent refs contain substantive deltas:

- `codex/s02-idle-foreground` `c4228cabaec5bf135a6f8a066aab857b3cced87f` diverges at `8345900d9b41360718d42142076ec71936593f94`; adds S02 overlay/window behavior and integration regressions. Unintegrated review branch.
- `codex/s09-aggregate-work-final-review` `abd44fc0089ade8f4bd310ba4f8f26f56d694b0f` diverges at `81b71fb77b735c415dff2db66f2569e100b15a2c`; adds workload/correction evidence (69 keys, 45 distinct embedded, seven-role 2-of-3 graph, two root rotations, 22 signature checks, 58,504 signed bytes, repeated three times). Runtime/provider qualification remains blocked.
- `codex/s09-native-parity-review` `f7e81d7ec1c906c9ce6de830adb08df4ad48e656` diverges at `35978ca553e861b067658477d2cc1120ebb6d02d`; adds native canonical-signature/root-rotation regression corpus.
- `codex/s09-strict-ed25519` `dde44fec06b4807e04734082b3690ae5eca58e4b` diverges at `6c2f15f98341060c2dc1714641f7a0b3eb7be492`; carries policy proposal/review and tests, with timestamp lexical parity and authorized-key workload budget still open. No policy change is accepted.
- `feature/SVC-04-proxy-ingress` `feb7d4466ff4d31cce580e1d5fc7cf55b19c6df7` diverges at `b091fc89efb40bd83f17b1776b2933fe80b308c0`; adds authenticated QA ingress and tests.
- `codex/s13-status-reconciliation` `df5c19856963b223b3c699a819b98e36d67729f1` diverges from `integration/standalone-s09` at `33a76e6429731d3050236afaaaae131c945f7f35`; changes PLAN, OPEN_DECISIONS, ADR-004 and S13 records. Requires steward/owner review; no gate update was inferred.
- S11 dependency inventory implementation and S02 lifecycle correction commits are ancestors of `54ac431`, so their source is already represented. Later S11/license and Discord final-review tips add review records only. Native TUF feasibility/hardening/corpus and the S09 aggregate qualification are likewise ancestors where the relation sweep reports ancestor.

No divergent ref was treated as a replacement candidate. The snapshot links/records scoped status and keeps each review, policy proposal, and test scope separate. The updated dashboard PR run `47169692763` finished **FAIL** at the single `foundation_pe_hardening` assertion; the other 89 Windows CTests passed. Tests/build for this documentation change are NOT_RUN beyond `git diff --check`.

## Runtime lifecycle follow-up · 2026-12-03

S04 exact source `927027711acb2c9e6112c0d858eeca2cf8347a38` and combined S03/S04 merge `f5236633c6202569d38aae05c780261d5f23a7dd` are Sol **REVIEWED_PASS**. Corrected S03 `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c` was merged without rewriting history. The assigned branch was pushed after owner identity, full outgoing commit, source diff, and high-risk literal credential-pattern checks; no credential matches were found. Draft PR #7 targets the selected coordination candidate `54ac431`. Exact-head run `47176751305` (#71) **FAIL** solely at `foundation_pe_hardening`; Windows build PASS and 90/91 CTests passed. The S04 visual lifecycle tests carry `gpu-hw` and were excluded by `windows-msvc-ci`; local and dynamic S04 tests remain NOT_RUN pending an approved pinned Windows desktop environment. Docs PR #4 exact-head run `47177247056` (#72) **FAIL** only at the same helper gate; 89/90 Windows CTests passed. `git diff --check` PASS. PR #7 remains draft/unmerged; MOT-001 gate remains intact.

MOT-007 documentation snapshot commit `b96109e2ce4b048ccae4b218585ae69722da18e0` records run #72 and the S04 `gpu-hw` test exclusion. Exact-head PR workflow #73 (`47178846202`) for that docs SHA completed on attempt 2. Attempt 1 failed `integration_overlay.warp.coalescing-and-idle` at the unsynchronized `>=990` mailbox merge assertion; attempt 2 passed the coalescing case and the other 88 scheduled CTests. The retry's only CTest failure was the known `foundation_pe_hardening` helper CFG/CET gate (89/90 passed); all other workflow jobs passed. The one-off timing failure and its repeat result are retained as separate evidence, not erased. Documentation remains NOT_ACCEPTED until maintainer review; it does not change integration or release status. A deterministic test-only correction is in progress on `codex/mot-002-deterministic-coalescing`, based on `aa7448d`; it is not part of this docs SHA or PR #4.

Status update pushed as `982aed491aa6e211ef15320ff7c25855b02de6d0`. Exact-head docs PR workflow #74 (`47182680288`) **FAIL** only at `foundation_pe_hardening`; 89/90 Windows CTests passed, including `coalescing-and-idle` after the retry. MOT-002 now has Sol **REVIEWED_PASS** at `08ead229ce881ed6a92c1576f4f7af00342f7620`; exact PR run #75 (`47183076348`) passed that WARP case and 90/91 Windows CTests, with the same helper as the only CTest failure and all other jobs passing. Local compile/GPU execution remains NOT_RUN. The test fix stays on PR #2, which remains draft and unmerged. MOT-001 remains the only failure in both exact runs; no gate or release status changed.

Run #76 (`47184832788`) verified the docs PR head `33c57cd10dd1974789a25d94b281cbaf1742cc56`: build and other workflow jobs passed; 89/90 Windows CTests passed, with only `foundation_pe_hardening` failing. No renderer source changed in this run. This records the latest checked docs snapshot; PRs remain draft and unmerged.
