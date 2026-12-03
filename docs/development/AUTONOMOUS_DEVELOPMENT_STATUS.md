# Autonomous development status

> **Historical snapshot only — 2026-11-30.** The status below records the campaign state at that date and is retained for audit history. It is not the live dashboard; several branch tips, decisions, CI results, and session states have since changed. Use [INTEGRATION_CANDIDATE.md](INTEGRATION_CANDIDATE.md) for the 2026-12-03 candidate selection and current verified status. Historical rows below do not imply that their branch is current or that later work is accepted.

The repository, not any conversation, is the source of truth. Current candidate evidence and source precedence are recorded in [the integration candidate snapshot](INTEGRATION_CANDIDATE.md); older session evidence remains scoped to its exact recorded commit.

## Current state

| Field | Value |
| --- | --- |
| Integration branch | `integration/autonomous-dev` (worktree `Motchi-worktrees/integration`) |
| Integration base | `origin/main` `ceef719` + Session 02G + S00 + S03 + S02 + S01 merges |
| Current sessions | **RESUMED 2026-11-30.** Local WIP checkpoint commits for S06, S07, S08 and OD-09 are not accepted, merged or pushed; fix and review loops continue |
| Lead | Claude Sonnet 5.5 (same lead session model; new lead session, 2026-11-30) |
| Active agents | Owner staffing rule: up to five concurrent Codex `gpt-6-luna` and exactly one concurrent `gpt-6.2-sol`; Astra forbidden. Minimize Claude token use (weekly limit about 89% used; reset 2026-12-04); delegate reviews, debugging, verification and docs to Codex. See [operating rules](ORCHESTRATOR_HANDOFF.md#operating-rules) |
| Active researcher | none |
| Main branch | `ceef719`, unchanged; final merge is already authorized after PLAN completion and acceptance gates pass (owner decision A) |

## Sessions

| Session | Packages | Status | Branch / evidence |
| --- | --- | --- | --- |
| S00 | FND-01, FND-02 | ACCEPTED (P0 PARTIAL until consumer sign-off and owner merge) | `feature/FND-01-02-foundation` `d51fc38`; [handoff](../handoffs/S00.md) |
| S03 | MOD-01, MOD-02 | ACCEPTED (real-game FPS profile BLOCKED, OD-01) | `feature/MOD-01-02-model-config` `75ee465`; [handoff](../handoffs/S03.md) |
| S02 | GFX-01, GFX-02 | ACCEPTED (in-game, mixed-DPI, multi-monitor lanes NOT_RUN/BLOCKED) | `feature/GFX-01-02-renderer` `19aa559`; [handoff](../handoffs/S02.md) |
| S01 | UI-01, UI-02 | ACCEPTED (capture-profile approval for the pixel lane pending; in-game lanes BLOCKED) | `feature/UI-01-02-clickgui` `164686e`; [handoff](../handoffs/S01.md) |
| S04 | HOST-01, HOST-02 | ACCEPTED (real game BLOCKED OD-01; mixed DPI, IME, fullscreen NOT_RUN) | `feature/HOST-01-02-host` `62a6ebf`; [handoff](../handoffs/S04.md) |
| S05 | REL-01, REL-02 | ACCEPTED (Luna draft, Sol review REWORK 1 P0 + 5 P1 fixed, go-tuf v2.6.0 approved as TUF provider, LD-11; full composed Q10 gate BLOCKED until S06/S07/S09; production key custody open per OD-08 proposal) | `feature/REL-01-02-release` `c591569`; [handoff](../handoffs/S05.md) |
| S06 | PRV-01, PRV-02 | WIP; V2 alignment not started. Launch remains disabled; exact-image execution and authenticated helper binding are BLOCKED. | WIP checkpoint; not accepted |
| S07 | SVC-01..03 | WIP; passes A (config loader, stale reservations) and A2 (V2 admission, golden replay) complete; A3 (browser login provider side) handed to Sol. Nothing accepted. | WIP checkpoints `a72f114` / `1c69d6d`; not accepted |
| S08 | UX-01, UX-02 | Round 3 done (WIP); V2 alignment remains outstanding. Nothing accepted. | WIP checkpoint `c990caf`; not accepted |
| S09a | Early integration slice | NOT_RUN; starts after S07 A3, A4 routes and B audit/inventory, then S06/S08 V2 alignment and individual acceptance. Not acceptance. | [handoff](ORCHESTRATOR_HANDOFF.md#next-action) |
| OD-09 | overlay lifetime validation | ACCEPTED. Root cause was fixture owner-topmost promotion timing, not a product defect. Debug/Release non-hw 81/81, interactive `gpu-hw` 40/40, selftest 32/32, deps/paths 626 inputs, cmake-graph 52, zero violations; standalone non-topmost-owner lane PASS. CI #34 green at `358b1ab`; merged `b3e81fc`. | Accepted evidence; monitor migration, DPI, focus/minimize real transitions NOT_RUN; game BLOCKED |
| R-S02-2 | idle-wakeup flake | Sol investigation queued after S06 re-review | `fix/S02-idle-wakeup` |
| S09 | INT-01, INT-02 | NOT_RUN | waits on S04–S08 |
| S10 | PERF-01, PERF-02 | NOT_RUN | waits on S09; game lane BLOCKED |
| S11 | BLD-01, BLD-02, OPS-01 | NOT_RUN | waits on S09 |
| S12 | REV-01 | NOT_RUN | waits on S09–S11 |
| S13a | OD-01 feasibility review | Sol review REWORK; revised draft committed on `docs/OD01-feasibility` (`77fbdb5`), awaiting final Sol review. OD-01 remains technically unresolved; draft lists five decisive experiments. | [handoff](ORCHESTRATOR_HANDOFF.md#roadmap-adjustments-2026-11-30) |
| S13 | HOST-03 | NOT_RUN; engineering task, no owner-decision blocker. Demonstrate and independently review supported bootstrap and complete startup flow, reusing existing PoCs first; waits on engineering dependencies | [OWNER_DECISIONS](../OWNER_DECISIONS.md#od-01--bootstrap-and-game-integration) |
| S14 | PROD-01 | NOT_RUN; campaign-scoped validation is an engineering task. Dedicated VPS/domain/site/forum/public production infrastructure are out of scope and not blockers. Production distribution remains NO-GO; Beta/Stable publication owner-only | OWNER_DECISIONS OD-02/08/11 |

## Gates and findings

| Item | State |
| --- | --- |
| Canonical Stage 0 / G2, canonical G4 | BLOCKED / NO-GO (unchanged) |
| Reference G3/G4 | BLOCKED (unchanged) |
| Production distribution | NO-GO (unchanged) |
| Failed acceptance criteria | none open. S03 CI run 46225395316 failed (clang/libstdc++ incomplete type in `json::Value`); fixed in `75ee465`, rerun green. S02 CI runs #9 and #10 (46245878421) failed (hosted WARP SEGFAULT and timing); fixed in `dd09403`/`52a81fe`, rerun 46271499904 green |
| Open P0/P1/P2 findings | F-01 (service attempt charging, S07) open from planning. 02G `OverlayWindow` WM_CLOSE defect closed in S02 (tests `external-wm-close`, `main-window-selection`). S02 residual risk R-S02-1: a removed D3D12 device cannot confirm completion, so its objects are freed after a bounded grace (`removedDeviceRetireMs`); S10 stress-tests it and S13 re-decides for a game host |
| S02 known limitations | Mixed DPI, real `WM_DPICHANGED`, monitor/adapter change, multi-monitor/hybrid GPU, compositor restart and OOM on the hardware lane NOT_RUN (S04/S10); `gpu-hw` lane is a local/self-hosted gate, excluded explicitly on hosted CI; retirement-overlap guard has no direct test (unreachable by design); `queue_signal.cpp` is an intentional link seam (BLD-02 allowlist) |
| S00 known limitations | CMake graph check cannot see interface-library edges (include check covers them); only controller side of pipe protocol pinned (S06 adds provider side); STRICT toolchain-mismatch rejection NOT_RUN |
| S03 known limitations | Config root ACL left to the host; worker destructor joins a stuck job (S04 must quarantine on stop timeout); model/config libraries built on the MSVC lane only; long/UNC roots NOT_RUN |
| Contract errata | CE-01 … CE-10 applied as Runtime V1.0 Errata 1.0.1 (wording only, ABI unchanged), CI #16 green, merged at `6df1c14`; list in the [orchestrator handoff](ORCHESTRATOR_HANDOFF.md#contract-errata-queue-runtime-v10-wording-no-abi-change) |
| Startup/Pipe V2 + HTTP V2 | Accepted for owned standalone QA after six Sol passes and five independent reviews (final ACCEPT WITH EDITS; P2 edits applied); merged at `ac563b2` and `77b6767`, CI #31 and #33 green, 679 Go contract tests; V1 bytes frozen. Live browser/provider qualification NOT_RUN. |
| Go module CI discovery | CI discovers and tests every Go module using `build/ci/foundation/go-modules.txt`; merged `8a50b09`, CI #30 green. |
| OD-09 hardware lane | Requires a foreground interactive session; hidden/background run is BLOCKED (exit 3). Run `gpu-hw` lanes from the interactive shell. Hosted CI does not run them; this is an explicit coverage gap. |

## Test results

| Scope | Command / run | Result |
| --- | --- | --- |
| S00 lead rerun, clean `out/` | Debug + Release configure/build/CTest, `go test -count=1 ./...`, `foundationcheck selftest` | PASS · CTest 11/11 ×2, all Go packages ok, selftest 26/26 |
| S00 CI, `d51fc38` | [run 46221578782](https://github.com/m4teaaja/Motchi/actions/runs/46221578782) | PASS · 9/9 jobs incl. Linux gcc/clang and Go ubuntu; `ci-gate` green |
| ci-gate negative probe, `f0e680a` | [run 46222083602](https://github.com/m4teaaja/Motchi/actions/runs/46222083602) | PASS (expected rejection) · `forbidden-paths` and `ci-gate` red, others green |
| S03 lead rerun, clean `out/`, `75ee465` | same commands plus `foundationcheck deps` and `paths` | PASS · CTest 22/22 ×2, selftest 26/26, deps/paths 454 inputs 0 violations |
| S03 CI, `ec5cad2` | [run 46225395316](https://github.com/m4teaaja/Motchi/actions/runs/46225395316) | FAIL · `c-header-linux (clang)` compile error in `json.h` |
| S03 CI, `75ee465` | [run 46225831200](https://github.com/m4teaaja/Motchi/actions/runs/46225831200) | PASS · 9/9 jobs, `ci-gate` green |
| S02 CI, `0a8ccfc` (run #9) and `38f1b72` (run #10) | run #10: [46245878421](https://github.com/m4teaaja/Motchi/actions/runs/46245878421) | FAIL · run #10 hosted WARP: `warp.bounded-device-recovery` SEGFAULT, `warp.resize-while-gpu-busy` timing (61/63). Run #9 also failed; its log was not inspected (that head lacked the `gpu-hw` preset exclusion the developer had warned about, added in `38f1b72`) |
| S02 independent review (Codex `gpt-6.2-sol`, read-only), `38f1b72..88911fd` | order and verdict in the S02 handoff | REWORK · 3 P0 (2 confirmed and fixed, 1 accepted residual risk), 3 P1, 1 P2 |
| S02 lead rerun, clean `out/`, uncommitted tree = `19aa559` | Debug + Release incl. `gpu-hw` and `gpu-warp`, `go test`, `foundationcheck selftest|deps|paths` | PASS · CTest 96/96 ×2, selftest 26/26, deps/paths 529 inputs 0 violations |
| S02 CI, `19aa559` | [run 46271499904](https://github.com/m4teaaja/Motchi/actions/runs/46271499904) | PASS · 9/9 jobs, `ci-gate` green, the two failing tests pass on the hosted runner (single run; flakiness to be tracked in S10/S11) |

| S01 independent review (Codex `gpt-6.2-sol`, read-only) | order and verdict in the S01 handoff | REWORK · 3 P1 (HEX commit on CANCEL, consumed-make ledger, CMake gate false positive), fixed by Codex |
| S01 lead rerun, clean `out/`, `164686e` | Debug + Release + CI preset, `go test`, `foundationcheck selftest|deps|paths|cmake-graph` | PASS · CTest 100/100 ×2 and 67/67 (CI preset), selftest 32/32, deps/paths 587 inputs 0 violations, cmake-graph 44 inputs 0 violations, gitleaks clean |
| S01 CI, `164686e` | CI #14 on `feature/UI-01-02-clickgui` (5m 37s) | PASS · green, including the first hosted run of the direct-link `--graphviz` cmake-graph gate |

| S04 independent review (Codex `gpt-6.2-sol`, read-only) | order and verdict in the S04 handoff | REWORK · 6 P1 (capture release lost on resize and on overflow, consumed-make poisoning a later press, initialize-failure cleanup and locking, dropped retained settings snapshot, tests not proving the concrete quarantine), 1 P2; all fixed by Codex |
| S04 pixel lane | `visual_host_desktop.hw.pixel-parity` in the lead's interactive session | FAIL 1 in 4 after the fixes (restart image differed), then FAIL on first run after a DWM-counter settle gate (stalled on an idle window); settle logic rewritten (state condition plus three identical reads 50 ms apart) · PASS 50/50 under load from three parallel agents |
| S04 lead rerun, clean `out/`, `62a6ebf` | Debug + Release + CI preset, `go test`, `foundationcheck selftest|deps|paths|cmake-graph` | PASS · CTest 117/117 ×2 and 81/81 (CI preset), selftest 32/32, deps/paths 608 inputs 0 violations, cmake-graph 51 inputs 0 violations, gitleaks clean |
| S04 CI, `62a6ebf` | CI #18 on `feature/HOST-01-02-host` (6m 7s) | PASS · green |

| S05 independent review (Codex `gpt-6.2-sol`, read-only) | order and verdict in the S05 handoff | REWORK · 1 P0 (provider not qualified, no signed vectors), 5 P1 (floors without digests, case-insensitive decoding and minMinor handling, unbounded read and symlink paths, cancellation after lock, hard-coded skew), 1 test P1; all fixed by Codex `gpt-6.2-sol` high |
| S05 lead rerun, `0583d58` | `go mod verify`, `go vet ./...`, `go test -count=1 ./...`, `go test -count=10 ./tests/security/release`, `foundationcheck selftest|deps|paths`, `GOOS=linux go vet` | PASS · all Go packages ok incl. signed vectors with disposable keys, selftest 32/32, deps/paths 604 inputs 0 violations, gitleaks clean (the Codex sandbox could not download four modules; the lead ran `go mod tidy` and set the 12-module allowlist) |
| S05 CI, `0583d58` | CI #20 | FAIL · both `go-test` jobs: `GOPROXY=off` in the workflow could not resolve go-tuf (environment, not code) |
| S05 CI, `c591569` | CI #22 (5m 0s) | PASS · workflow now uses the official Go proxy, pinned by go.sum and the checksum database |
| S08 lead rerun (draft, not committed; reworked for OD-03/OD-05) | full verification script | PASS on a quiet machine; under parallel agent load `integration_overlay.*.coalescing-and-idle` failed twice (R-S02-2 reproduced under load, passes alone, to be investigated by Sol) |

## Recent commits

| SHA | Branch | Summary |
| --- | --- | --- |
| S05 merge `1a7e1c6` | integration/autonomous-dev | Merge S05 at `c591569` |
| `c591569` | feature/REL-01-02-release | CI workflow uses the Go module proxy for the approved TUF provider |
| `0583d58` | feature/REL-01-02-release | S05 handoff (commits `c31abe4` deps, `8224f62` release, `5c77312` tests) |
| S04 merge `b5372f4` | integration/autonomous-dev | Merge S04 at `62a6ebf` |
| `62a6ebf` | feature/HOST-01-02-host | S04 handoff (commits `71db791` host-common, `461f2b3` standalone, `ac49d9b` tests) |
| S01 merge | integration/autonomous-dev | Merge S01 at `164686e` |
| `164686e` | feature/UI-01-02-clickgui | S01 handoff (commits `69ae710` gate, `6120e8a` libraries, `99d0b53` tests) |
| `d15cf64` | integration/autonomous-dev | Merge S02 at `19aa559` |
| `19aa559` | feature/GFX-01-02-renderer | S02 handoff (fix commits `dd09403` code, `52a81fe` tests) |
| S03 merge | integration/autonomous-dev | Merge S03 at `75ee465` |
| `75ee465` | feature/MOD-01-02-model-config | Lead fix: `json::Value` constructors after `Member` |
| `ec5cad2` | feature/MOD-01-02-model-config | S03 head (6 commits from `17f2c50`) |
| `47b1d8d` | integration/autonomous-dev | P1 order and steward scope grants |
| `2cc4513` | integration/autonomous-dev | S00 acceptance record |
| `d51fc38` | feature/FND-01-02-foundation | S00 head |

## Pull requests

None opened. GitHub CLI is absent and the lead does not open PRs through the owner's browser without need. The consolidated review unit is `integration/autonomous-dev` against `main`, to be opened by the owner or on request.

## Owner decisions

| Decision | State |
| --- | --- |
| Install required development tools | Granted in chat 2026-11-29 |
| OD-01 … OD-12, A, B, C | **DECIDED 2026-11-29** in chat, recorded in [OWNER_DECISIONS](../OWNER_DECISIONS.md) and the [register](../OPEN_DECISIONS.md). OD-01 stays technically unresolved until the complete supported startup flow is demonstrated. Impact list: lead decision LD-12 in the handoff |
| Campaign infrastructure and validation | Clarified 2026-11-30: existing CT 600 Tailscale Funnel suffices for development, integration and QA. Dedicated VPS/domain/site/forum/public production infrastructure are out of scope and do not block S13, campaign-scoped S14 validation or final merge. Keep backend endpoint configurable. S13/S14 have engineering work, no current owner-decision blocker. |
| Owner action | Discord login in Chrome for live S07 checks once the service shape is stable. Until then use fake client; live Discord is NOT_RUN. No new owner decision is required. |
| Merge to `main` | Owner decision A authorizes the final merge after PLAN is complete, all acceptance criteria pass, final integration review and full relevant verification; verify healthy `main`. No earlier merge; this does not publish Beta or Stable. |
| Delete probe branch `fix/S00-ci-gate-negative-probe` and all other project branches | Granted for after the final merge and verification of `main`, after evidence is preserved in the docs; `main` must be the only remaining project branch |

## Next action

Campaign resumed 2026-11-30. Follow the ordered sequence in the [orchestrator handoff](ORCHESTRATOR_HANDOFF.md#next-action): complete S08/S06/S07 fix and re-review loops, lead verification, atomic commits, push, CI on exact SHAs and merge; amend Startup/Pipe V1; run S02 idle investigation, OD-09, S09–S14; then final `main` merge and branch cleanup under owner decisions A/C.
