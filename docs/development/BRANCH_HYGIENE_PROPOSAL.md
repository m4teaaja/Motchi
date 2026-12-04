# Remote branch hygiene proposal

**Audit time**: 2026-12-04 13:57 UTC (14:57 Europe/Berlin)

**Repository**: `m4teaaja/Motchi`, remote `origin`

**Audit branch/worktree**: `codex/branch-hygiene-audit` at the supplied candidate `f3b7d537d178905a30c9c33950a92beb6b33b712`

## Scope and source

The audit of existing branch and PR state was read-only. No pre-existing local or remote branch, ref, commit, protection rule, or worktree content was modified. A new local audit branch, worktree, and proposal commit were created; no remote ref changed. The only tracked content change on that branch is this report. No fetch or prune was used; the authoritative remote head list came directly from `git ls-remote --heads origin`, and every remote head needed for ancestry analysis was already available locally.

Reviewed repository guidance: `AGENTS.md`, `PLAN.md`, `docs/architecture/ARCHITECTURE.md`, `docs/OPEN_DECISIONS.md`, `docs/sessions/SESSION_INDEX.md`, `docs/development/GIT_WORKFLOW.md`, `docs/development/GITHUB_SETUP.md`, `docs/development/RELEASE_WORKFLOW.md`, and `docs/research/SOURCE_REPOSITORY_AUDIT.md`. GitHub PR metadata, bodies, merged discussion timelines (issue, inline review, and review submissions), and inline review-thread endpoints were read through the connected GitHub API.

Commands and queries used:

- `git status --short --branch`, `git worktree list --porcelain`, `git remote -v`, `git branch --list`, `git show-ref`, and `git config --local --get user.name` / `user.email`.
- `git ls-remote --symref origin HEAD` and `git ls-remote --heads origin` (read-only authoritative refs).
- `git rev-list --left-right --count origin/main...f3b7d537d178905a30c9c33950a92beb6b33b712`, `git merge-base origin/main <candidate>`, and per-head `git merge-base --is-ancestor <head> <candidate>` plus `git rev-list --count <candidate>..<head>`.
- For every attached remote branch worktree, `git -C <worktree> status --porcelain`; all were clean at audit time.
- GitHub API `GET /repos/m4teaaja/Motchi/pulls?state=open&per_page=100` and `...?state=closed&per_page=100`; review submissions for open PRs #1–#7.

## Remote/main/candidate relation

At audit time the remote symbolic `HEAD` and `refs/heads/main` both resolve to `2371bd5e580bc34a10edc034de39a656cf02f1cf`. The supplied candidate is `f3b7d537d178905a30c9c33950a92beb6b33b712`; remote `main` is its ancestor, with `0` commits on main not in the candidate and `264` commits on the candidate not in main. The candidate is therefore not yet integrated into main. The pre-existing primary checkout was clean but its local `main` was one commit behind `origin/main`; it was left untouched.

The audit worktree was created from the exact candidate SHA on a new local branch. It has no remote tracking ref and has not been pushed.

## Classification key

Each remote branch has exactly one classification below, as a time-bounded snapshot of the audit. These are temporary review labels, not GitHub actions or a permanent branch policy. They do not override the binding campaign end state in [Owner Decisions A and C](../OWNER_DECISIONS.md): after final integration and verification establish a healthy `main`, preserve relevant evidence, resolve any necessary unmerged work, and clean up all other project development and test branches so `main` is the only project branch.

- **KEEP** — integration anchor (`main`); retain.
- **ACTIVE** — an attached worktree exists (clean at audit time), or the branch is otherwise still owned/under review. Attachment is treated as an ownership hold; a clean worktree does not establish that its owner has released it.
- **SUPERSEDED** — the head is fully represented by a later accepted integration and there is no remaining owner, PR, worktree, or unique evidence dependency.
- **ARCHIVE** — preserve a branch-only commit or review/evidence trail while its disposition is unresolved.
- **SAFE_TO_DELETE** — no necessary unmerged work, open PR, attached worktree, or unique review/evidence dependency would be lost. This is a current disposition only after final integration and fresh exact-SHA checks; it is not permission to delete.

For the ancestry column, `in candidate (0)` means the remote head is an ancestor of the candidate; `+N` means that many commits exist on the remote branch outside the candidate. A `+N` head must be preserved until its work is explicitly resolved.

## Remote branch inventory

The inventory contains all 63 heads returned by `git ls-remote --heads origin`. Attached worktrees were clean. `—` means no attached worktree or no open PR association was observed.

| Remote branch | Remote HEAD | Candidate relation | Worktree | Open PR | Class | Evidence / rationale |
|---|---|---:|---|---:|---|---|
| `codex/discord-admin-mock-boundaries` | `3569f236f3515b9f61240680f9cfff16da419567` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; preserve owner hold. |
| `codex/discord-admin-mock-final-review` | `577b0ea641b363d09d49d658e9cab425bc71329b` | +1 | attached, clean | — | ACTIVE | Branch-only commit and attached review worktree. |
| `codex/discord-admin-mock-review` | `2df36755163450c6f351aab2da8be5d90496f182` | +1 | attached, clean | — | ACTIVE | Branch-only commit and attached review worktree. |
| `codex/integration-development-candidate` | `f3b7d537d178905a30c9c33950a92beb6b33b712` | in candidate (0) | attached, clean | — | ACTIVE | Supplied candidate; main integration still pending. |
| `codex/mot-001-s06-rework` | `e7f3a731aa67e58c51b147cf853932ae23b8563c` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; branch is included in candidate ancestry. |
| `codex/mot-002-renderer-regression` | `08ead229ce881ed6a92c1576f4f7af00342f7620` | in candidate (0) | attached, clean | #2 | ACTIVE | Open draft PR; PR body documents local WARP evidence and hosted CI caveat. |
| `codex/mot-003-runtime-lifecycle` | `f5236633c6202569d38aae05c780261d5f23a7dd` | in candidate (0) | attached, clean | #7 | ACTIVE | Open draft PR; combined S03/S04 dependency is explicit in PR body. |
| `codex/mot-003-worker-io-cancel` | `79a0d6d65f1a166a995df76ed8f1ce3cd7d50a8c` | in candidate (0) | attached, clean | #6 | ACTIVE | Open draft PR; PR #7 states this head is its ancestor and says not to integrate both separately. |
| `codex/mot-004-native-workload` | `45c2d7b482f6e149ec00b5bb15436d207624b9d4` | in candidate (0) | attached, clean | #1 | ACTIVE | Open draft PR; owner profile/work budget remains blocked per PR body. |
| `codex/mot-005-006-python-ci` | `34a4067933bd3b3eea5d9ecaa35715ad92d475ba` | in candidate (0) | attached, clean | #5 | ACTIVE | Open draft PR with CI evidence and unresolved existing hardening gate. |
| `codex/mot-007-source-reconciliation` | `8c4b50817f674e91476ce03bdb9a8359abc28648` | in candidate (0) | attached, clean | #4 | ACTIVE | Open draft PR; evidence is snapshot-bound and owner decision is unchanged. |
| `codex/mot-008-guardv2-lock` | `4fe2fb8406a3443b88a4d0530278e0c21493877f` | in candidate (0) | attached, clean | #3 | ACTIVE | Open draft PR; deterministic queue observation remains NOT_RUN per PR body. |
| `codex/s00-consolidated-development-candidate` | `dfcf1536a0c040cb40f6636c05ed16e5f43c4543` | in candidate (0) | attached, clean | — | ACTIVE | Attached candidate worktree; retain until owner releases it. |
| `codex/s00-helper-pe-hardening` | `46222ebccc9bdc3f11c37aa6d6e6ca0c0f26768d` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate includes this head. |
| `codex/s00-s09-evidence-reconciliation` | `0caca6d0aae64edf7774b4a6353583da08fd85af` | +1 | attached, clean | — | ACTIVE | Branch-only evidence commit and attached worktree. |
| `codex/s02-idle-foreground` | `c4228cabaec5bf135a6f8a066aab857b3cced87f` | +8 | attached, clean | — | ACTIVE | Eight branch-only commits; attached worktree; preserve pending owner disposition. |
| `codex/s02-lifecycle-correction` | `2c0f0a303dd6b24641a909a9f2a46d2d70a9cded` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate includes this head. |
| `codex/s02-lifecycle-correction-review` | `0bec88f2d205576a7e96998b30b2faed054c191a` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s02-lifecycle-final-review` | `f53d3709a501b216ec63829853cd60d743ddd380` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s02-lifecycle-independent-review` | `788bfafafc55880a5b309afde51980433337808e` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s02-lifecycle-lifetime-review` | `f3b604f87995e89c6cedaa81ebebc534cf35669b` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s05-durable-state-specification` | `4f8b99faec82718c33b1379d9d10657b4df76cc5` | in candidate (0) | — | — | ARCHIVE | The S05 handoff is in the candidate but not yet in `main`; retain through final integration. It is a post-main cleanup candidate only after fresh SHA, worktree/local changes, PR, evidence, and no-necessary-work-lost checks. |
| `codex/s07-discord-admin-bot-design` | `b69e16cb71c382feb4adbcb4ff49d7cbf6a75573` | +1 | attached, clean | — | ACTIVE | Branch-only design/evidence commit and attached worktree. |
| `codex/s09-aggregate-work-final-review` | `abd44fc0089ade8f4bd310ba4f8f26f56d694b0f` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s09-aggregate-work-qualification` | `81b71fb77b735c415dff2db66f2569e100b15a2c` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-aggregate-work-review` | `8a52ed8fdd00014ee4f8c8c407c7d1d9023c3008` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s09-native-parity-review` | `f7e81d7ec1c906c9ce6de830adb08df4ad48e656` | +3 | attached, clean | — | ACTIVE | The original test commit `abca181b85ade0d4ea4914f3b19d14286ea772b5` from `feature/s09-native-verifier-parity` is already an ancestor of this active review ref. Preserve its corpus, review/evidence commits, hosted [run 46828428986](https://github.com/m4teaaja/Motchi/actions/runs/46828428986), and [S09 handoff](../handoffs/S09.md#L120) before final branch cleanup. |
| `codex/s09-native-tuf-compatibility` | `86b7a7c3b3966b35384f2b1685a2910c8cd3bf8f` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-native-tuf-extend` | `d4c8a748b275d0f559522c23bd29d732b8224328` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-native-tuf-feasibility` | `6c10712a78453d591ce30a6fda096c932b74cdfb` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-native-tuf-hardening` | `c0a2e3f67fbdf224ffea7e8ab3bdf52aa3e25122` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-native-tuf-high-key-workload` | `67aa7f7e1549ad5ea46bbaa807c1d084aad69a20` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-native-tuf-independent-review` | `cf4a1be8981db4e8e7ef7da4241db8624d6432cf` | in candidate (0) | attached, clean | — | ACTIVE | Attached review worktree; candidate contains this head. |
| `codex/s09-native-tuf-regression-corpus` | `2780d3029439325b8218fe55c5d15808682e6112` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s09-strict-ed25519` | `dde44fec06b4807e04734082b3690ae5eca58e4b` | +9 | attached, clean | — | ACTIVE | Nine branch-only commits; attached worktree; preserve. |
| `codex/s11-dependency-inventory` | `db23270095fe8899a4bcf0b0f751010041942c8d` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `codex/s11-dependency-inventory-final-review` | `0ff9113d7394993451a3eda92d5bf1afb047476d` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s11-dependency-inventory-review` | `7e942c7b3108af2e4bc027cdaf30647b727e1d26` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s11-go-licenses-review` | `723fe2e6395a1d0d00e0a9ed9fd0415275731bdf` | +1 | attached, clean | — | ACTIVE | Branch-only review commit and attached worktree. |
| `codex/s12-standalone-recovery-review` | `8f1dfb3fa0dd78099a2806166b2c83a6f85dac3d` | in candidate (0) | attached, clean | — | ACTIVE | Attached review worktree; candidate contains this head. |
| `codex/s13-status-reconciliation` | `df5c19856963b223b3c699a819b98e36d67729f1` | +1 | attached, clean | — | ACTIVE | Branch-only reconciliation commit and attached worktree. |
| `codex/s13a-supported-host-decision` | `5db357425834f9ea9a52ee6a6cf1d6dd0050c31f` | +1 | attached, clean | — | ACTIVE | Branch-only decision-review commit and attached worktree. |
| `codex/svc-03-committed-header-fix` | `994d29043dd544a2db389addcfa70c0669f6855f` | +5 | attached, clean at prior SHA | — | ACTIVE | Current remote head advanced by fast-forward; attached worktree remains at prior `0b4d7aa` SHA, clean and one commit behind. No open PR. Exact-head CI [run 47378105198](https://github.com/m4teaaja/Motchi/actions/runs/47378105198): eight jobs passed; `windows-native` failed only `foundation_pe_hardening` because `motchi_provisioner.exe` lacks Control Flow Guard and CET shadow stack compatibility; packaging graph was skipped and `ci-gate` failed. Keep this branch and worktree. |
| `docs/native-game-integration-findings` | `e17acd56aa20244b0277b37ed0ed27364dbabf0e` | in candidate (0) | attached, clean | — | ACTIVE | Attached docs worktree; candidate contains this head. |
| `feature/CONTRACT-runtime-v1-errata` | `a2e6ca993f59643ae441f11791bf82c7f4000a6a` | in candidate (0) | attached, clean | — | ACTIVE | Contract errata worktree attached; candidate contains this head. |
| `feature/CONTRACT-startup-service-proposal` | `2ceb03b23efc416047b9acddb175916e958b7bc5` | in candidate (0) | attached, clean | — | ACTIVE | Contract proposal worktree attached; candidate contains this head. |
| `feature/FND-01-02-foundation` | `d51fc38f156814dbc9758bca7e253a4e9c13abe9` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/GFX-01-02-renderer` | `19aa55928fe6278aca588b4581ae1c4f3d654337` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/HOST-01-02-host` | `62a6ebf3afd4d178d8dbab8908716e35f8a44a0e` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/HOST-OD09-overlay-lifetime` | `358b1abfe29872fcfa356d3a033f1bb573b003d3` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/INT-01-02-s09-recovery` | `1f00da7bd2ef263f637707efa95d54560cc3c054` | in candidate (0) | attached, clean | — | ACTIVE | Attached recovery worktree; candidate contains this head. |
| `feature/MOD-01-02-model-config` | `75ee4657c54340fee4546d6668937366a850b839` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/REL-01-02-release` | `c591569dcc9d369132a5d256cfc6949e06238d69` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/S00-overnight-checkpoint` | `54ac431fd0206ef409ba46a23136ed10fd038de6` | in candidate (0) | attached, clean | #1–#7 base | ACTIVE | Seven open drafts target this older base; keep the base and branches until PR disposition is explicit. |
| `feature/S02-idle-regression-closure` | `be1715a8c6ff337a7acb71ef106c22a9ab1bcb7d` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `feature/S02-window-event-lifecycle` | `0a1376506ef96a793468d7dd1f2396c05b8705ab` | in candidate (0) | attached, clean | — | ACTIVE | Attached worktree; candidate contains this head. |
| `feature/SVC-04-proxy-ingress` | `feb7d4466ff4d31cce580e1d5fc7cf55b19c6df7` | +1 | attached, clean | — | ACTIVE | Branch-only commit and attached worktree. |
| `feature/UI-01-02-clickgui` | `164686e6fb24487de9e7da21fb8ca24bcee130b6` | in candidate (0) | attached, clean | — | ACTIVE | Attached feature worktree; candidate contains this head. |
| `feature/s09-native-verifier-parity` | `abca181b85ade0d4ea4914f3b19d14286ea772b5` | +1 | — | — | ARCHIVE | Original test commit is already an ancestor of active `codex/s09-native-parity-review` at `f7e81d7ec1c906c9ce6de830adb08df4ad48e656`. Preserve the corpus and hosted [run 46828428986](https://github.com/m4teaaja/Motchi/actions/runs/46828428986), with the disposition and evidence recorded in [S09 handoff](../handoffs/S09.md#L120), before retiring this ref during final cleanup. |
| `fix/CI-nested-go-modules` | `7727cf0d23de8038a20126be017bc4a1ffcb0921` | in candidate (0) | attached, clean | — | ACTIVE | Attached fix worktree; candidate contains this head. |
| `fix/S00-ci-gate-negative-probe` | `f0e680a154c101e8ac4877866a3900858e8fae01` | +1 | — | — | ARCHIVE | Deliberate negative probe (`docs/ci-negative-probe.md`, marked never merge). Preserve its expected-red evidence, including [hosted run 46222083602](https://github.com/m4teaaja/Motchi/actions/runs/46222083602) and [the status record](AUTONOMOUS_DEVELOPMENT_STATUS.md#L66), before retiring the branch during final cleanup. Never merge this probe. |
| `integration/autonomous-dev` | `a61e2831c930b5064d5e77defaa0352e1195d281` | in candidate (0) | attached, clean | — | ACTIVE | Attached integration worktree; candidate contains this head. |
| `integration/standalone-s09` | `33a76e6429731d3050236afaaaae131c945f7f35` | in candidate (0) | attached, clean | — | ACTIVE | Attached integration worktree; candidate contains this head. |
| `main` | `2371bd5e580bc34a10edc034de39a656cf02f1cf` | in candidate (0) | attached, clean | — | KEEP | Authoritative integration branch. Never include in cleanup. |

**Counts at audit time**: KEEP 1 · ACTIVE 59 · SUPERSEDED 0 · ARCHIVE 3 · SAFE_TO_DELETE 0. These labels expire as a cleanup decision after final integration; the target end state is `main` as the sole project branch.

## Post-audit remote delta · 2026-12-04 15:00 UTC

A fresh read-only `git ls-remote --heads origin` snapshot contains 64 branch refs. All 63 refs in the 13:57 UTC audit snapshot remain at their recorded SHAs; the only addition is `codex/svc-03-committed-header-fix` at `0b4d7aa3a2c26d547f3968e11523f296c9c29417`. Its push was verified at 2026-12-04 14:58:51 UTC. The existing worktree at `C:/Users/mateaaja/Documents/Motchi-worktrees/svc-03-committed-header-fix` is attached, clean, and at that exact SHA. The branch is four commits ahead of candidate `f3b7d537d178905a30c9c33950a92beb6b33b712`. GitHub reports no open PR for this head.

CI run [47358411368](https://github.com/m4teaaja/Motchi/actions/runs/47358411368) ran against the exact branch SHA. Eight jobs passed. `windows-native` failed at `foundation_pe_hardening` because `motchi_provisioner.exe` lacks Control Flow Guard and CET shadow stack compatibility; the packaging graph step was skipped, and the dependent aggregate gate failed. This records the observed result without changing the branch's classification.

**Current remote classification totals**: KEEP 1 · ACTIVE 60 · SUPERSEDED 0 · ARCHIVE 3 · SAFE_TO_DELETE 0 (64 total). The earlier 13:57 UTC audit totals above remain the historical snapshot. The new ref is ACTIVE; retain the remote branch and its attached worktree. No branch or worktree cleanup is proposed or authorized by this delta.

## Latest remote-head update · 2026-12-04 16:48 UTC

A fresh read-only `git ls-remote --heads origin` snapshot contains 64 branch refs. Compared with the prior 15:00 UTC snapshot, the only movement is `codex/svc-03-committed-header-fix`, from `0b4d7aa3a2c26d547f3968e11523f296c9c29417` to `994d29043dd544a2db389addcfa70c0669f6855f`; all other 63 refs are unchanged. Git confirms the new SHA is a descendant of the prior head by one commit, so this was a normal fast-forward. The attached worktree `C:/Users/mateaaja/Documents/Motchi-worktrees/svc-03-committed-header-fix` is clean but remains checked out at the prior `0b4d7aa` SHA, one commit behind the live remote head. GitHub reports no open PR for this branch.

Exact-head CI run [47378105198](https://github.com/m4teaaja/Motchi/actions/runs/47378105198) had eight jobs pass. `windows-native` failed only `foundation_pe_hardening`: `motchi_provisioner.exe` is missing Control Flow Guard and CET shadow stack compatibility. The packaging graph was skipped and `ci-gate` failed. The current classification totals remain KEEP 1 · ACTIVE 60 · SUPERSEDED 0 · ARCHIVE 3 · SAFE_TO_DELETE 0 (64 total); only the SVC branch head changed, and it remains ACTIVE. No cleanup is proposed or authorized.

## PR and review evidence

The GitHub API returned seven open draft PRs (#1–#7) and no closed PRs. All seven currently target `feature/S00-overnight-checkpoint` at `54ac431fd0206ef409ba46a23136ed10fd038de6`, not `main`. Their heads are all ancestors of the supplied candidate, but the PRs remain open and retain their own CI and review context. PR #6's S03 correction is already an ancestor of PR #7's combined S03/S04 head; the PR #7 body explicitly directs maintainers to select the combined PR #7 and not integrate PR #6 separately. Keep both refs until the owner resolves that relationship.

GitHub issue-comment timelines, inline review comments/threads, and review-submission lists were empty for PRs #1–#7. PR descriptions contain authored review/evidence summaries (including local review records and exact-run CI caveats); repository handoffs are also cited. Those statements are not the same as a current GitHub approval. This proposal does not infer approval, mergeability, or acceptance from them. The connected API returned no closed PRs, so no closed-PR review evidence was available to associate with other branches.

## Proposed disposition and guardrails

No branch cleanup is to be executed now. The supplied candidate is not yet integrated, and all current classifications are temporary audit labels. Preserve all seven open PRs, their shared old base, all attached worktrees, and every branch with commits outside the candidate until final integration review resolves them. Preserve the native verifier corpus and review evidence, including the original `abca181` commit now reachable from `codex/s09-native-parity-review` at `f7e81d7`, the hosted [run 46828428986](https://github.com/m4teaaja/Motchi/actions/runs/46828428986), and [S09 handoff line 120](../handoffs/S09.md#L120). Preserve the negative probe's expected-red result, the hosted [run 46222083602](https://github.com/m4teaaja/Motchi/actions/runs/46222083602), and [status record line 66](AUTONOMOUS_DEVELOPMENT_STATUS.md#L66); never merge the probe. Retire both refs only during the final cleanup after this evidence is preserved in repository documentation.

`codex/s05-durable-state-specification` is currently classified ARCHIVE because its handoff is not yet in `main`; its head was contained by the audited candidate, and it had no attached worktree, open PR, candidate-exclusive commits, or GitHub review submission at audit time. It is a conditional post-main cleanup candidate only: verify its exact remote SHA, worktree/local changes, PR and evidence dependencies, and that no necessary unmerged work would be lost before final cleanup.

## Final cleanup lifecycle (after final integration)

1. Complete final integration under Owner Decision A: satisfy applicable acceptance criteria, conduct final integration review and the full relevant test suite, complete documentation and evidence, and have an independent reviewer and green CI approve the exact reviewed SHA. An authorized maintainer merges that SHA into `main` without further owner approval, then verifies that `main` is healthy. This is not authorization for Beta or Stable publication.
2. At the final healthy `main` SHA, take a fresh remote-ref snapshot and inspect local refs and worktrees. For every project development/test branch, record its exact remote SHA and check worktree attachment and local changes, open PR state, review/evidence dependencies, ownership, and ancestry to current `main`.
3. Before deleting any branch, preserve its relevant research, results, review, and CI evidence in repository documentation. Resolve or explicitly preserve any necessary unmerged work; verify that no necessary work will be lost. For the negative probe, preserve the expected-red evidence cited above, never merge it, and retire it only in this final cleanup.
4. Treat the S05 row as a conditional post-main proposal only. Apply the same fresh exact-SHA, worktree/local-change, PR, evidence-dependency, and no-necessary-work-lost checks before deleting that ref.
5. Once those checks are recorded, clean up all remaining project development and test branches and their obsolete local worktrees in accordance with Owner Decision C and the Git workflow's evidence and local-change safeguards. Preserve protected review and CI records in documentation before refs are removed.
6. Verify and record the end state: `main` is the only project branch.

This checklist records the required final lifecycle; it does not execute cleanup. Owner Decision C supplies conditional authorization for campaign-end cleanup after final integration and evidence checks. No unresolved conflict remains with the Git workflow's authorization, evidence-preservation, and local-change safeguards. Current classifications are not cleanup authorization, and no ref or worktree is to be deleted by this proposal.
