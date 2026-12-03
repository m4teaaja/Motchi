# Integration candidate and current campaign status

**Snapshot: 2026-12-03.** This is the current campaign status source. It replaces the live-status claims in [AUTONOMOUS_DEVELOPMENT_STATUS.md](AUTONOMOUS_DEVELOPMENT_STATUS.md), which is retained as a historical snapshot through 2026-11-30. It does not change phase assumptions or acceptance gates in [PLAN.md](../../PLAN.md), owner decisions, ADRs, or the test strategy.

## Candidate selection

The coordinated development candidate is `feature/S00-overnight-checkpoint` at **`54ac431fd0206ef409ba46a23136ed10fd038de6`**. It is the most complete reviewed baseline found in this reconciliation and is the base of the current scoped PRs. This designation is for development coordination only: it is not an accepted integration, release candidate, or replacement for the repository's `main` integration branch. No candidate PR has been merged.

| Ref | Exact tip | Relationship to candidate | Assessment |
| --- | --- | --- | --- |
| `origin/feature/S00-overnight-checkpoint` | `54ac431fd0206ef409ba46a23136ed10fd038de6` | Candidate itself | Selected development baseline |
| `origin/codex/s00-consolidated-development-candidate` | `dfcf1536a0c040cb40f6636c05ed16e5f43c4543` | Ancestor, 26 commits behind | Superseded snapshot |
| `origin/integration/autonomous-dev` | `a61e2831c930b5064d5e77defaa0352e1195d281` | Ancestor, 67 commits behind | Historical integration line; not current candidate |
| `origin/integration/standalone-s09` | `33a76e6429731d3050236afaaaae131c945f7f35` | Ancestor, 41 commits behind | Historical S09 line; not current candidate |
| `origin/main` | `2371bd5e580bc34a10edc034de39a656cf02f1cf` | Diverged; contains the separate owner closed-beta risk decision | Preserve; not a candidate ancestor or descendant |

The prior externally examined `54ac431fd0206ef409ba46a23136ed10fd038de6` is still the exact selected tip, rather than a proxy for a newer head. Targeted ancestry checks also found `origin/feature/S02-window-event-lifecycle` (`0a137650`), `origin/codex/s05-durable-state-specification` (`4f8b99f`), and `origin/codex/s09-native-tuf-compatibility` (`86b7a7c`) to be ancestors of the candidate. The newer `origin/codex/s11-go-licenses-review` (`723fe2e`), `origin/codex/s13a-supported-host-decision` (`5db3574`), and `origin/codex/s00-s09-evidence-reconciliation` (`0caca6d`) are divergent from it and remain unaccepted. These refs are not silently folded into the selected candidate.

## Current audit workstreams

Classifications follow the project test strategy. `IMPLEMENTED` describes code present on a named branch; it is not acceptance. `INTEGRATED` and `ACCEPTED` are not claimed for these PRs.

| Audit | Status and exact evidence | Remaining work |
| --- | --- | --- |
| MOT-001 helper hardening | **BLOCKED** on candidate `54ac431`: CI run `47157409645` failed `foundation_pe_hardening`; the Go helper lacks actual CFG/CET instrumentation. PE metadata alone is not hardening. | A supported CFG/CET-capable compiler/toolchain or approved helper scope is needed. CI gate remains intact. |
| MOT-002 renderer pacing | **IMPLEMENTED**, branch `codex/mot-002-renderer-regression`, head `aa7448defe1ca0693b6e6512b1ecf79bfe43395f`; source **REVIEWED_PASS** by Sol; PR [#2](https://github.com/m4teaaja/Motchi/pull/2) is draft. Exact PR run `47167082530` **FAIL** overall only at `foundation_pe_hardening`; the named WARP pacing test **PASS** in 2.65 s. Earlier run `47107791173` had the intermittent assertion; baseline run `47157409645` passed. Local Windows/WARP verification **NOT_RUN**. | Keep test harness fix pending the required gate; determine whether production overlay's ignored 50 ms frame-latency result has observable impact. Production code remains unchanged. |
| MOT-003 runtime lifecycle | **IMPLEMENTED**, branch `codex/mot-003-worker-io-cancel`, head `5233c1310633eb46523f3bdcac14ca21bf5fc64f`; source **REVIEWED_PASS** by Sol; PR [#6](https://github.com/m4teaaja/Motchi/pull/6) draft. `git diff --check` **PASS**. Windows build/dynamic tests locally **NOT_RUN**. Exact CI run `47169311979` was in progress at snapshot time. | Record exact-head CI and determine whether the composed S04 runtime lifecycle needs changes; quarantine/no-force-teardown guarantees remain. |
| MOT-004 native trust workload | **IMPLEMENTED**, branch head `45c2d7b482f6e149ec00b5bb15436d207624b9d4`; source **REVIEWED_PASS**; PR [#1](https://github.com/m4teaaja/Motchi/pull/1) draft. Go format/vet and diff checks **PASS**. Aggregate native TUF workload tests locally **NOT_RUN**. Exact CI run `47165787875` **FAIL** overall only at `foundation_pe_hardening`; Windows build and other CTest cases passed. | Run the aggregate workload executable on an approved configured host. No provider cutover or product qualification is claimed. |
| MOT-005 Python CI | **IMPLEMENTED**, branch `codex/mot-005-006-python-ci`, head `34a4067933bd3b3eea5d9ecaa35715ad92d475ba`, PR [#5](https://github.com/m4teaaja/Motchi/pull/5) draft. Local Python tests **PASS**. Exact PR run `47169046048` has Python job **PASS**; overall run was in progress at snapshot time. | Record exact-head overall gate; it remains dependent on MOT-001 hardening. |
| MOT-006 Codex branch CI | **IMPLEMENTED** in the same branch/head as MOT-005: push filtering includes `codex/**`, Python job is a required gate. PR #5 exact-head workflow is running. | Confirm full run conclusion and retain push-path filtering for historical docs-only branches. |
| MOT-007 source reconciliation | **IMPLEMENTED**, branch `codex/mot-007-source-reconciliation`, head `1dcbbcfb9aea058f05e38400f0f904530a5fc551`; PR [#4](https://github.com/m4teaaja/Motchi/pull/4) draft. `git diff --check` **PASS**; tests/build **NOT_RUN** (docs only). Exact CI run `47167795348` **FAIL** overall only at `foundation_pe_hardening`; the other jobs passed. | Update this status when exact-head workflow results change; no merge or phase exit is implied. |
| MOT-008 GuardV2 locking | **IMPLEMENTED**, branch head `04bcebd3cfd08ab3d08eb07b64426d8c780edddd`; source at `e607ba9782ca51640ef697ecdf9d390cf3482ecc` **REVIEWED_PASS** by Sol. Focused Go tests, vet, and diff check **PASS**; PostgreSQL 17.12 integration and concurrent checkpoint-race tests **NOT_RUN**. PR [#3](https://github.com/m4teaaja/Motchi/pull/3) draft. Exact CI run `47167084896` **FAIL** overall only at `foundation_pe_hardening`. | Isolated PostgreSQL integration/race evidence and required gate green after MOT-001 is resolved. |

## Integration and gates

- Current coordination candidate: `feature/S00-overnight-checkpoint` at `54ac431fd0206ef409ba46a23136ed10fd038de6`.
- `origin/main` remains at `2371bd5e580bc34a10edc034de39a656cf02f1cf`; it is divergent from the candidate and has not been changed by this work.
- PRs #1–#6 target the candidate as draft review proposals. **No code is yet `INTEGRATED` or `ACCEPTED` from those PRs.**
- Exact PR workflows `47165787875` (MOT-004), `47167082530` (MOT-002), `47167084896` (MOT-008), and `47167795348` (MOT-007) completed with overall **FAIL** solely because Windows CTest `foundation_pe_hardening` rejects `motchi_provisioner.exe` for missing CFG/CET instrumentation. In run `47167082530`, the named WARP pacing test passed. The Python job passed in baseline run `47157409645` and exact PR run `47169046048`; that latter workflow and MOT-003 run `47169311979` were still active at snapshot time. A local or partial PASS does not make a candidate accepted.
- Canonical Stage 0/G2 and canonical G4 remain **BLOCKED / NO-GO**. Reference G3/G4 remain **BLOCKED**. Production distribution remains **NO-GO**. No architecture decision, release authorization, or phase exit is changed here.

## Source precedence

For current work, use this snapshot with the actual branch/PR and workflow evidence. The binding project boundaries and phase assumptions remain in [AGENTS.md](../../AGENTS.md), [PLAN.md](../../PLAN.md), [OWNER_DECISIONS.md](../OWNER_DECISIONS.md), [OPEN_DECISIONS.md](../OPEN_DECISIONS.md), ADRs, and [TEST_STRATEGY.md](../quality/TEST_STRATEGY.md). Historical session handoffs are retained; their status applies only to their recorded commit unless explicitly verified against a newer exact SHA.
