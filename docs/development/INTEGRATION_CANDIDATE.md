# Integration candidate and current campaign status

## Current combined candidate snapshot · 2026-12-03

This is the current campaign source of truth. It supersedes the older 54ac baseline snapshot below and the live-status claims in [AUTONOMOUS_DEVELOPMENT_STATUS.md](AUTONOMOUS_DEVELOPMENT_STATUS.md), which remains historical through 2026-11-30. Phase assumptions and acceptance gates in [PLAN.md](../../PLAN.md), owner decisions, ADRs and the test strategy remain unchanged.

**Local testing candidate:** `codex/integration-development-candidate` at `3c2b6a8c17c8fbb7fa9d33491757a5c99b7739c7`, built from `54ac431fd0206ef409ba46a23136ed10fd038de6`. It locally combines draft PRs #1, #2, #3, #4, #5 and #7. It also merges `origin/main` at `2371bd5e580bc34a10edc034de39a656cf02f1cf` through local merge commit `1c5143d`; this preserves the owner’s Stage 0 closed-Beta risk decision in `README.md`. The local candidate is not pushed, merged to `main`, accepted or a release candidate. Exact-candidate hosted CI is **NOT_RUN**.

### PR selection and dependencies

All seven PRs remain open drafts against `feature/S00-overnight-checkpoint` at `54ac431`. PR #6 is not separately merged into the local candidate: its corrected S03 commit `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c` is an ancestor of PR #7, so PR #7 is the only S03/S04 integration unit in the candidate. PR #3’s test correction is in its updated head `82d3e5bc3071dc20965cdda75259c1e0c30a55cb`.

| PR | Candidate role | Exact PR head | Latest known hosted CI | Current evidence |
| --- | --- | --- | --- | --- |
| [#1](https://github.com/m4teaaja/Motchi/pull/1) | MOT-004 native TUF workload tests | `45c2d7b482f6e149ec00b5bb15436d207624b9d4` | Run #63, **FAIL** at the Windows PE hardening CTest and `ci-gate`; other reported jobs passed. | Aggregate native workload: scoped local **PASS**; aggregate owner budget/provider qualification **BLOCKED**. |
| [#2](https://github.com/m4teaaja/Motchi/pull/2) | MOT-002 renderer pacing regression | `08ead229ce881ed6a92c1576f4f7af00342f7620` | Run #75, **FAIL** at the Windows PE hardening CTest and `ci-gate`; other reported jobs passed. | Local combined-candidate renderer WARP suite: 7/7 **PASS**, including the exact no-waits/no-allocations assertion. |
| [#3](https://github.com/m4teaaja/Motchi/pull/3) | MOT-008 GuardV2 lock correction and test repair | `82d3e5bc3071dc20965cdda75259c1e0c30a55cb` | Run #78 is **IN_PROGRESS**. | PostgreSQL 17.12 durable integration: **PASS**. Deterministic queued checkpoint-failure race and optional service subprocess: **NOT_RUN**. |
| [#4](https://github.com/m4teaaja/Motchi/pull/4) | MOT-007 reconciliation documentation | `8c4b50817f674e91476ce03bdb9a8359abc28648` | Run #77, **FAIL** at the Windows PE hardening CTest and `ci-gate`; other reported jobs passed. | Documentation diff check **PASS**; this snapshot supersedes its older candidate claims. |
| [#5](https://github.com/m4teaaja/Motchi/pull/5) | MOT-005/006 Python CI and Codex branch coverage | `34a4067933bd3b3eea5d9ecaa35715ad92d475ba` | Run #67, **FAIL** at the Windows PE hardening CTest and `ci-gate`; the Python job **PASS**. | Python test gate is present in the local candidate; no gate was relaxed. |
| [#6](https://github.com/m4teaaja/Motchi/pull/6) | Standalone S03 alternative | `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c` | Run #70, **FAIL** at the Windows PE hardening CTest and `ci-gate`; other reported jobs passed. | Source is included once through PR #7; do not integrate this PR separately when selecting #7. |
| [#7](https://github.com/m4teaaja/Motchi/pull/7) | Combined S03 + S04 lifecycle | `f5236633c6202569d38aae05c780261d5f23a7dd` | Run #71, **FAIL** at the Windows PE hardening CTest and `ci-gate`; other reported jobs passed. | Combined-candidate S04 host lifecycle tests on WARP and hardware: 2/2 **PASS**. |

### Combined-candidate verification

| Classification | Evidence at candidate `3c2b6a8c17c8fbb7fa9d33491757a5c99b7739c7` |
| --- | --- |
| **PASS** | Strict Windows Debug preset configured against the pinned MSVC/CMake/Ninja/SDK; the full 181-step native build completed successfully. The Go executable SHA matched the repository lock. |
| **PASS** | Nine targeted CTests: all seven renderer WARP integration cases and both S04 host lifecycle cases (`integration_host.overlay-lifetime.warp` and `.hw`). |
| **NOT_RUN** | Full hosted CI on this combined candidate SHA; local build and targeted tests do not replace the required exact-SHA CI gate. |
| **FAIL** | Prior exact-head CI for each draft branch still rejects the Go helper at `foundation_pe_hardening`; this gate remains unchanged. |
| **BLOCKED** | MOT-001 product helper hardening/qualification. The separate native S06 slice at `79bea93fc97266f392929b2d49e7ca3c82c184e8` is **REWORK** after independent review and is not included in this candidate. Go remains the selected helper. |
| **NOT_RUN** | MOT-008 deterministic queued-GuardV2/checkpoint-failure race; no timing-based assertion or production test hook was introduced. |
| **BLOCKED** | MOT-004 provider qualification and aggregate work budget; no owner cap or runtime threshold was added. |

Build and CTest transcripts are in ignored `out/candidate-build.log` and `out/candidate-targeted-ctest.log` in the local candidate worktree. The exact candidate SHA and these local results are development evidence only; no `ACCEPTED` or release status is claimed.

## Historical 54ac baseline snapshot · 2026-12-03

The following baseline selection and branch comparisons are retained as a historical snapshot, not as the current integration state.

## Historical candidate selection

The coordinated development candidate is `feature/S00-overnight-checkpoint` at **`54ac431fd0206ef409ba46a23136ed10fd038de6`**. It is the selected coherent baseline for the current scoped PRs, not an assertion that it contains all newer branch work. No later ref is both an accepted integration and a full replacement for this baseline; several later refs contain substantive, unintegrated deltas listed below. This designation is for development coordination only: it is not an accepted integration, release candidate, or replacement for the repository's `main` integration branch. No candidate PR has been merged.

| Ref | Exact tip | Relationship to candidate | Assessment |
| --- | --- | --- | --- |
| `origin/feature/S00-overnight-checkpoint` | `54ac431fd0206ef409ba46a23136ed10fd038de6` | Candidate itself | Selected development baseline |
| `origin/codex/s00-consolidated-development-candidate` | `dfcf1536a0c040cb40f6636c05ed16e5f43c4543` | Ancestor, 26 commits behind | Superseded snapshot |
| `origin/integration/autonomous-dev` | `a61e2831c930b5064d5e77defaa0352e1195d281` | Ancestor, 67 commits behind | Historical integration line; not current candidate |
| `origin/integration/standalone-s09` | `33a76e6429731d3050236afaaaae131c945f7f35` | Ancestor, 41 commits behind | Historical S09 line; not current candidate |
| `origin/main` | `2371bd5e580bc34a10edc034de39a656cf02f1cf` | Diverged from common base `ceef71955c6612724e297537649b522ffc653d3c`: candidate has 163 commits ahead and is missing 1 main commit | Preserve; not a candidate ancestor or descendant |

The prior externally examined `54ac431fd0206ef409ba46a23136ed10fd038de6` is still the exact selected tip, rather than a proxy for a newer head. Targeted ancestry checks also found `origin/feature/S02-window-event-lifecycle` (`0a137650`), `origin/codex/s05-durable-state-specification` (`4f8b99f`), and `origin/codex/s09-native-tuf-compatibility` (`86b7a7c`) to be ancestors of the candidate. The newer `origin/codex/s11-go-licenses-review` (`723fe2e`), `origin/codex/s13a-supported-host-decision` (`5db3574`), and `origin/codex/s00-s09-evidence-reconciliation` (`0caca6d`) are divergent from it and remain unaccepted. These refs are not silently folded into the selected candidate.

## Historical branch comparison relative to 54ac

The following newer refs were compared by merge-base and unique commit-range paths against `54ac431`. Their code or evidence is not part of the selected candidate unless noted as an ancestor. Branch existence, tests, and review artifacts do not imply acceptance.

| Ref | Tip and relation | Unique work / current disposition |
| --- | --- | --- |
| `origin/codex/s02-idle-foreground` | `c4228cabaec5bf135a6f8a066aab857b3cced87f`, diverged at `8345900d9b41360718d42142076ec71936593f94` | Substantive `overlay.cpp`/`overlay_window.cpp` and integration test changes qualify an idle-foreground regression. Material S02 work; review branch, not integrated. |
| `origin/codex/s02-lifecycle-final-review` | `f53d3709a501b216ec63829853cd60d743ddd380`, review tip diverged at `cdf6407a7033b9a624bb0f47cea39f93a16d3bd1` | Adds final lifecycle review evidence. Its correction source code is already represented by ancestor commits in the candidate; review record remains unintegrated. Other lifetime-review refs are also divergent review records. |
| `origin/codex/s09-aggregate-work-final-review` | `abd44fc0089ade8f4bd310ba4f8f26f56d694b0f`, diverged at `81b71fb77b735c415dff2db66f2569e100b15a2c` | Adds aggregate TUF workload/correction evidence: named fixture reports 69 generated keys, 45 distinct embedded, 7-role 2-of-3 graph, two root rotations, 22 signature checks and 58,504 signed bytes over three repeats. Runtime/provider qualification remains BLOCKED. |
| `origin/codex/s09-native-parity-review` | `f7e81d7ec1c906c9ce6de830adb08df4ad48e656`, diverged at `35978ca553e861b067658477d2cc1120ebb6d02d` | Adds native parity regression corpus for canonical signatures and root rotation. Test-only delta at this tip; not integrated. |
| `origin/codex/s09-strict-ed25519` | `dde44fec06b4807e04734082b3690ae5eca58e4b`, diverged at `6c2f15f98341060c2dc1714641f7a0b3eb7be492` | Adds review/consumer evidence, ADR-005 proposal amendment and tests. Strict policy remains review-only; timestamp lexical parity and authorized-key workload budget remain open. No policy/provider cutover is approved. |
| `origin/codex/s11-dependency-inventory-final-review` / `origin/codex/s11-go-licenses-review` | `0ff9113d7394993451a3eda92d5bf1afb047476d` / `723fe2e6395a1d0d00e0a9ed9fd0415275731bdf`; divergent review tips | Inventory implementation itself is already an ancestor of the candidate. These tips add review handoffs only; acceptance remains scoped to those reviews. |
| `origin/codex/s13-status-reconciliation` | `df5c19856963b223b3c699a819b98e36d67729f1`, diverged from `origin/integration/standalone-s09` at `33a76e6429731d3050236afaaaae131c945f7f35` | Changes PLAN, OPEN_DECISIONS, ADR-004, S13 session/index/handoff. Governance reconciliation only; requires steward/owner review and does not alter this candidate's gate assumptions. |
| `origin/feature/SVC-04-proxy-ingress` | `feb7d4466ff4d31cce580e1d5fc7cf55b19c6df7`, diverged at `b091fc89efb40bd83f17b1776b2933fe80b308c0` | Adds authenticated QA proxy ingress in service code and integration tests. Substantive isolated service work; not integrated with this candidate. |
| `origin/codex/discord-admin-mock-final-review` | `577b0ea641b363d09d49d658e9cab425bc71329b`, review tip from `3569f236f3515b9f61240680f9cfff16da419567` | Adds privacy review evidence. Boundary test source is already in the candidate; final review record is not. |
| `origin/main` | `2371bd5e580bc34a10edc034de39a656cf02f1cf`, 1 commit from common base | Contains the separate owner closed-Beta risk decision described below; must be reconciled in any later integration. |

Current `main` adds the owner's 2026-12-02 closed-Beta risk decision in `README.md`: development may proceed with that explicitly scoped intent while public/Stable release remains blocked and the technical Stage 0 gate is unchanged. The selected candidate predates and does not contain that commit. Any later integration must reconcile this owner record with the candidate on the reviewed integration base; the draft PRs here do not supersede it or authorize a release.

## Historical audit workstreams at 54ac baseline

Classifications follow the project test strategy. `IMPLEMENTED` describes code present on a named branch; it is not acceptance. `INTEGRATED` and `ACCEPTED` are not claimed for these PRs.

| Audit | Status and exact evidence | Remaining work |
| --- | --- | --- |
| MOT-001 helper hardening | **BLOCKED** on candidate `54ac431`: CI run `47157409645` failed `foundation_pe_hardening`; the Go helper lacks actual CFG/CET instrumentation. PE metadata alone is not hardening. | A supported CFG/CET-capable compiler/toolchain or approved helper scope is needed. CI gate remains intact. |
| MOT-002 renderer pacing | **IMPLEMENTED**, branch `codex/mot-002-renderer-regression`, head `08ead229ce881ed6a92c1576f4f7af00342f7620`; source **REVIEWED_PASS** by Sol; PR [#2](https://github.com/m4teaaja/Motchi/pull/2) remains draft. Exact PR run `47183076348` (#75): WARP `coalescing-and-idle` **PASS**, 90/91 Windows CTests passed; overall **FAIL** only at `foundation_pe_hardening`. Other workflow jobs passed. The test-only fix gates an Empty build and verifies exactly 999 merges from 1,000 requests before a queued HUD repaint. Earlier run `47178846202` (#73) attempt 1 failed the timing-sensitive assertion; retry passed it. Local Windows/WARP **NOT_RUN**. Production code remains unchanged. | Keep PR draft; MOT-001 is still required for the overall gate. |
| MOT-003 runtime lifecycle | **IMPLEMENTED**, branch `codex/mot-003-worker-io-cancel`, head `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c`; source **REVIEWED_PASS** by Sol; PR [#6](https://github.com/m4teaaja/Motchi/pull/6) draft. `git diff --check` **PASS**. Replacement run `47170550231` built successfully; new `unit_config_persistence`, `unit_config_store`, and `unit_config_import` passed. Windows CTest 89/90; overall gate failed only at PE hardening. | Preserve quarantine/no-force-teardown guarantees; required gate remains blocked by MOT-001. |
| MOT-003 S04 runtime composition | **IMPLEMENTED**, branch `codex/mot-003-runtime-lifecycle`, exact merge head `f5236633c6202569d38aae05c780261d5f23a7dd`; corrected S03 `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c` is an ancestor via history-preserving merge. Combined source **REVIEWED_PASS** by Sol. `git diff --check` **PASS**. Draft PR [#7](https://github.com/m4teaaja/Motchi/pull/7); exact-head run `47176751305` (#71) **FAIL** solely at `foundation_pe_hardening`; Windows build **PASS**, 90/91 CTests passed. The S04 `gpu-hw` lifecycle tests were compiled but excluded from execution by the CI preset; local and dynamic S04 tests remain **NOT_RUN**. | Keep PR draft; obtain qualified Windows desktop lifecycle execution and resolve MOT-001 before acceptance. |
| MOT-004 native trust workload | **IMPLEMENTED**, branch head `45c2d7b482f6e149ec00b5bb15436d207624b9d4`; source **REVIEWED_PASS**; PR [#1](https://github.com/m4teaaja/Motchi/pull/1) draft. Go format/vet and diff checks **PASS**. Aggregate native TUF workload tests locally **NOT_RUN**. Exact CI run `47165787875` **FAIL** overall only at `foundation_pe_hardening`; Windows build and other CTest cases passed. | Run the aggregate workload executable on an approved configured host. No provider cutover or product qualification is claimed. |
| MOT-005 Python CI | **IMPLEMENTED**, branch `codex/mot-005-006-python-ci`, head `34a4067933bd3b3eea5d9ecaa35715ad92d475ba`, PR [#5](https://github.com/m4teaaja/Motchi/pull/5) draft. Local Python tests **PASS**. Exact PR run `47169046048`: Python job **PASS**; overall run **FAIL** only at `foundation_pe_hardening`. | Required gate remains dependent on MOT-001 hardening. |
| MOT-006 Codex branch CI | **IMPLEMENTED** in the same branch/head as MOT-005: push filtering includes `codex/**`, Python job is a required gate. Exact PR run `47169046048` has Python job **PASS** and overall **FAIL** only at `foundation_pe_hardening`. | Keep push-path filtering for historical docs-only branches. |
| MOT-007 source reconciliation | **IMPLEMENTED**, branch `codex/mot-007-source-reconciliation`; status snapshot checked at branch head `33c57cd10dd1974789a25d94b281cbaf1742cc56`; PR [#4](https://github.com/m4teaaja/Motchi/pull/4) remains draft. `git diff --check` **PASS**; tests/build **NOT_RUN** (docs only). Run `47178846202` (#73) at prior head `b96109e2` attempt 1 failed the timing-sensitive WARP assertion; attempt 2 passed that case and the other 88 tests, with only `foundation_pe_hardening` failing (89/90). Run `47182680288` (#74) at `982aed4` and `47184832788` (#76) at `33c57cd` each **FAIL** solely at the same helper gate; 89/90 Windows CTests and all other workflow jobs passed. | No merge or phase exit is implied; current blocker is MOT-001. |
| MOT-008 GuardV2 locking | **IMPLEMENTED**, branch head `04bcebd3cfd08ab3d08eb07b64426d8c780edddd`; source at `e607ba9782ca51640ef697ecdf9d390cf3482ecc` **REVIEWED_PASS** by Sol. Focused Go tests, vet, and diff check **PASS**; PostgreSQL 17.12 integration and concurrent checkpoint-race tests **NOT_RUN**. PR [#3](https://github.com/m4teaaja/Motchi/pull/3) draft. Exact CI run `47167084896` **FAIL** overall only at `foundation_pe_hardening`. | Isolated PostgreSQL integration/race evidence and required gate green after MOT-001 is resolved. |

## Integration and gates

- Current coordination candidate: `feature/S00-overnight-checkpoint` at `54ac431fd0206ef409ba46a23136ed10fd038de6`.
- `origin/main` remains at `2371bd5e580bc34a10edc034de39a656cf02f1cf`; it is divergent from the candidate and has not been changed by this work.
- PRs #1–#7 target the candidate as draft review proposals. **No code is yet `INTEGRATED` or `ACCEPTED` from those PRs.** PR #7 contains corrected S03 as its dependency plus S04; PR #6 separately reviews S03.
- Exact PR workflows `47165787875` (MOT-004), `47167082530` (earlier MOT-002), `47167084896` (MOT-008), `47167795348` (MOT-007), `47169046048` (MOT-005/006), `47169692763` (updated MOT-007), and `47177247056` (MOT-007 #72), `47178846202` (MOT-007 #73 retry), `47182680288` (MOT-007 #74), `47183076348` (MOT-002 #75), and `47184832788` (MOT-007 #76) completed with overall **FAIL** solely because Windows CTest `foundation_pe_hardening` rejects `motchi_provisioner.exe` for missing CFG/CET instrumentation. Runs #74, #75 and #76 each passed every other Windows CTest (89/90, 90/91 and 89/90 respectively) and all other jobs. MOT-002's exact-head WARP `coalescing-and-idle` passed on #75. S04 exact-head run `47176751305` (#71) also **FAIL** only at that gate, with successful Windows build and 90/91 CTests passing; its new S04 `gpu-hw` tests were excluded by the preset. Runs `47169692763` and `47170550231` each passed 89/90 Windows CTests. The new S03 cancellation store/persistence/import tests passed on `47170550231`. Python tests passed on `47169046048`. A local or partial PASS does not make a candidate accepted.
- Canonical Stage 0/G2 and canonical G4 remain **BLOCKED / NO-GO**. Reference G3/G4 remain **BLOCKED**. Production distribution remains **NO-GO**. No architecture decision, release authorization, or phase exit is changed here.

## Source precedence

For current work, use this snapshot with the actual branch/PR and workflow evidence. The binding project boundaries and phase assumptions remain in [AGENTS.md](../../AGENTS.md), [PLAN.md](../../PLAN.md), [OWNER_DECISIONS.md](../OWNER_DECISIONS.md), [OPEN_DECISIONS.md](../OPEN_DECISIONS.md), ADRs, and [TEST_STRATEGY.md](../quality/TEST_STRATEGY.md). Historical session handoffs are retained; their status applies only to their recorded commit unless explicitly verified against a newer exact SHA.
