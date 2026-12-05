# Orchestrator handoff

Resume point for a lead architect taking over the autonomous campaign. Read [AGENTS](../../AGENTS.md), [PLAN](../../PLAN.md), the [status dashboard](AUTONOMOUS_DEVELOPMENT_STATUS.md) and this file, then continue from **Next action**. Machine-local locations are written with environment variables. No absolute workstation path belongs in tracked files.

## Operating rules

- The owner resumed the campaign on 2026-11-30 with the same Claude Sonnet 5.5 lead model in a new lead session. Minimize Claude token use (weekly limit about 89% used; reset 2026-12-04) and delegate reviews, debugging, verification and documentation maintenance to Codex.
- **Team model (owner decision, 2026-12-05; supersedes the 2026-11-30 staffing counts and any one-agent rule).** Claude Sonnet 5.5 is lead orchestrator. Codex `gpt-6-luna` is the primary developer for complex, critical-path implementation. Claude Haiku 5.5 is the secondary developer for independent work packages, tests, small bug fixes, Python and CI, and is kept busy without further owner approval. `gpt-6.2-sol` is the independent reviewer. At most two implementing agents run at once; reviews may run in parallel when they do not disturb running implementations. Separate worktrees and non-overlapping file ownership; agents do not delegate; no competing edits to shared contracts; no documentation-only orders while implementable work is available; security and release requirements unchanged; Astra models forbidden. Each order carries session ID, base SHA, allowed paths and acceptance criteria. Pattern: implement, Sol read-only review, lead verification, atomic commits.
- **Owner limit handling:** the owner resets the Codex limit only when it is EMPTY. When a run reports "hit your usage limit", ping with `-Important`, then continue the interrupted session through `codex exec resume`. Never ask for a reset otherwise.
- Codex binary: the desktop app bundles `codex.exe` under `%ProgramFiles%\WindowsApps\OpenAI.Codex_*\app\resources\`. It is not on PATH. Its login lives in `%USERPROFILE%\.codex`, whose `auth.json` the lead never reads or copies. Prompt files are written to the scratchpad, not the repo.
- Each session works in its own worktree under `%USERPROFILE%\Documents\Motchi-worktrees\<branch-slug>` and branches from the current `integration/autonomous-dev` head.
- The lead reviews the diff, reruns the claimed tests, checks the GitHub Actions run for the exact head SHA, then merges with `--no-ff` into `integration/autonomous-dev` and pushes. Never push to or merge into `main`, never force-push.
- Commits use repository-local `m4teaaja` identity and the noreply email. No AI attribution or co-author trailers, whatever a tool default suggests.
- Reference directories remain read-only. Locate them through `MOTCHI_REFERENCE_A` and `MOTCHI_REFERENCE_B`; OD-06 authorizes relevant first-party reuse from either reference with source-to-destination path and digest provenance, applicable notices and source-by-source intent. No wholesale imports, old binaries or workspace-relative secrets.
- **Owner notifications (2026-11-29):** the owner wants status updates on Discord. Send them with `%LOCALAPPDATA%\MotchiTools\notify-discord.ps1 -Message "<German text>" [-Important]`. `-Important` adds `@everyone` and is reserved for: an owner decision or action is needed, a gate or CI failure the lead cannot resolve, a security concern, all agents blocked (Codex and the Claude fallback both out of quota), or the campaign finished or stopped. Post a normal update after each accepted session. The webhook URL is a secret that lives only in `discord-webhook.url` next to the script (owner-only ACL). It never goes into the repo, handoffs, memory, agent orders or logs; messages carry no email, absolute path or secret.
- CI results are read in the owner's signed-in Chrome (Claude in Chrome), read-only. The in-app browser is not signed in to GitHub, and the lead never signs in on the owner's behalf.

## Machine toolchain (this workstation)

Git is not on PATH. Use the GitHub Desktop copy: `%LOCALAPPDATA%\GitHubDesktop\app-3.7.1\resources\app\git\cmd\git.exe`. Git Credential Manager is configured for push.

| Tool | Location | Identity |
| --- | --- | --- |
| MSVC | VS Build Tools 2022 17.14.37906.3, `VC\Tools\MSVC\14.44.35207` | cl 19.44 |
| Windows SDK / FXC / DXC | `%ProgramFiles(x86)%\Windows Kits\10\bin\10.0.26100.0\x64` | 10.0.26100.0 |
| CMake / Ninja | `BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\{CMake\bin,Ninja}` | 3.31.6-msvc6 / 1.12.1 |
| Go | `%LOCALAPPDATA%\MotchiTools\go1.27.4\go\bin` | go1.27.4 windows/amd64, zip SHA-256 `178ab989…1e7e` (go.dev) |
| gitleaks | `%LOCALAPPDATA%\MotchiTools\gitleaks-8.30.1` | 8.30.1, zip SHA-256 `d29144de…fc4e` (release checksums); needs git on PATH |

Not present: GitHub CLI, Python, Docker, WSL, PostgreSQL. The owner authorized installing required tools on 2026-11-29.

To build from PowerShell, use a batch file: put `%ProgramFiles(x86)%\Microsoft Visual Studio\Installer` on PATH, `call vcvars64.bat`, then prepend the CMake, Ninja, git and Go folders. A one-line `cmd /c "vcvars64 && set PATH=...%PATH%"` loses the compiler because `cmd` expands `%PATH%` before vcvars runs. Lead verification commands are those in each session handoff.

## Lead decisions

| ID | Decision and rationale |
| --- | --- |
| LD-01 | Integration branch `integration/autonomous-dev` from `origin/main` `ceef719`. The 02G findings branch `e17acd5` was merged (`5e79cb2`) because S02/S04/S13 prompts and ADR-002/003/004 depend on its amendments. `main` is untouched pending owner review. |
| LD-02 | Original campaign dependency order: S00 → S01 → S02 → S03 → S04 → S05 → S06 → S07 → S08 → S09 → S10/S11 → S12 → S13 → S14. Current concurrency and resumption rules are in Operating rules. S13/S14 are engineering tasks with no current owner-decision blocker. |
| LD-03 | Developer tools installed user-locally from official sources with checksum verification. S00 recorded the pinned versions in `build/toolchains/toolchain-lock.json`. |
| LD-04 | S00 accepted with its six decisions (handoff "Design decisions"). Unmigrated A core files are assigned: `core/thread` and `core/log` to S02 (S00 contract review), `core/json` to S03. Core/platform seam tests stay in `tests/contract/foundation/` until a `tests/unit/` owner exists. |
| LD-06 | P1 order is S03 → S02 → S01 → S04, replacing the numeric order in LD-02. S00 froze only core/platform primitives, and A's UI widgets include the settings model (`app/setting.h`, S03) and the draw list/text system (`gfx/`, S02). S01 visual baselines also need the renderer. Running the producers first lets S01 port widgets onto real seams instead of inventing them. The PLAN allows any order among S01–S03. |
| LD-07 | Steward-granted scope additions: each P1 session may add only its own `add_subdirectory` lines to the root `CMakeLists.txt`. S03 may add A `core/json` to `client/runtime/core/` (with NOTICE-A provenance); S02 may add A `core/log` and `core/thread` there. `build/ci/foundation/policy.json` changes go to the lead as proposals. |
| LD-08 | S03 accepted with its decisions 3 (future-schema config read-only until an explicit migrate that copies it aside first) and 4 (preset delete moves to `.bak`). Lead fix `75ee465` made `json::Value` portable to clang/libstdc++ after CI run 46225395316 failed. The persistence worker joins rather than detaches on destruction. S04 must therefore quarantine, never destroy, a worker whose bounded `stop()` returns false. |
| LD-09 | S02 accepted. Steward applied S02 diffs 1–2 (`38f1b72`): the CI test preset excludes CTest label `gpu-hw` explicitly, because hosted runners have no GPU. The hardware lane is a local gate recorded per session, and a run without an adapter exits BLOCKED and fails rather than skipping. Diffs 3–4 (shader helper into `build/toolchains`, platform ownership of the pinned thread) are deferred to S11. Also accepted: more than 5 device losses in 120 s disables the overlay, and a stop whose GPU work never drains keeps resources alive and reports QUARANTINED, never freeing them. The overlay window is owned by the host window, which fixes the 02G main-window selection but joins the input queues of the render and host threads. Accepted for the Motchi-owned standalone host only: S04 must measure host input latency during a render-thread GPU stall, and S13 must re-decide for any game host. |
| LD-10 | S01 found that `foundationcheck cmake-graph` reads CMake's flattened target dependencies and so reports UI→platform for the legal chain UI→gfx→platform. The lead accepts the build-owner patch: a flattened forbidden edge is exempt only when the same configure's `--graphviz` direct-link graph shows no direct link and an allowed multi-hop path. The graph file is mandatory in the CI path (fail closed), and a deliberate direct edge is the negative control. Codex applies it under steward grant LD-10 (build/ci/foundation and the Windows configure step of ci.yml). Also decided: the ClickGUI discards uncommitted HEX/transient edits on CANCEL but keeps A's commit-on-blur otherwise, and the A tooltip and fade quirks are retained and documented. |
| LD-05 | Negative CI evidence uses throwaway branch `fix/S00-ci-gate-negative-probe` (a deliberate workstation-path file). It is never merged. Delete it only with owner authorization. |

LD-12 (owner decisions, 2026-11-29, [OWNER_DECISIONS](../OWNER_DECISIONS.md)): binding, supersede conflicting text. Impact: **S07** identity changes from a local identity to Discord OAuth/role/guild verification with a device-bound credential, one device per account, admin-only audited HWID reset, hierarchical role channels and no automatic promotion path; the Luna draft is reworked through the resume order. **S08** loses the password UI, gains Discord sign-in, Remember Me and the exactly-three-action error dialog (Retry, Continue without Motchi, Exit) with an unbounded-JVM-suspension guard; reworked by Sol after the review. **S06** provisions a fresh runtime on every start, no persistent cache, temporary loader files cleaned up. **S05** unchanged (TUF stays; owner-only promotion; key custody remains a documented proposal). **S13** is no longer owner-blocked but technically unresolved (supported bootstrap must be demonstrated and independently reviewed; reuse existing PoCs first). **OD-06**: reuse of reference B is authorized with provenance. **OD-09**: the overlay lives independently of the ClickGUI; the validation matrix (open/closed, repeated toggle, screen transitions, resize, fullscreen, minimize/restore, shutdown cleanup, idle overhead) becomes a S04/S09/S10 acceptance item. **A**: the campaign ends with a merge of `integration/autonomous-dev` into `main` and a healthy-`main` check; **C**: afterwards `main` is the only project branch (preserve evidence first). **B**: the lead and agents accept the S01 pixel lane and capture profile on independent technical review. Documents are reconciled by a Sol steward task (`OWNER_DECISION_RECONCILIATION.md`).

## Contract errata queue (Runtime V1.0 wording, no ABI change)

Collected from consumer sign-off. Apply them in one steward amendment with golden fixtures and an ADR-003 note once the S02 and S04 consumers have reviewed them. Until then, implementations follow the lead position.

| ID | Source | Clarification | Lead position |
| --- | --- | --- | --- |
| CE-01 | S03 | `create_info.data_root` allows 1,024 bytes; a runtime may impose a stricter, documented limit and return `E_INVALID_ARGUMENT` | Standalone `ScopedRoot` accepts drive-letter absolute paths up to 160 characters; S04 hosts supply a conforming root. Long-path support deferred |
| CE-02 | S03 | `frame_sample.frame_index` starts at 1 or higher | Adopt |
| CE-03 | S03 | Whether a new surface generation resets the frame counter | Reject the reset: the host frame counter is per instance and independent of surface generations |
| CE-04 | S03 | `MOTCHI_RT_SAMPLE_SYNTHETIC` samples are rejected unless the profile is `STANDALONE_DEV` | Adopt (S02 agreed CE-01..04) |
| CE-05 | S02 | Surface screen origin: `surface_info` carries no position | The runtime may make read-only geometry queries against the approved `surface_handle` (client rect origin, monitor). It never reads or alters anything else about the host window |
| CE-06 | S02 | Which DPI axis is authoritative | `dpi_x` is authoritative on windows-x64; `dpi_y` is informational |
| CE-08 | S01 review | Wheel events carry valid normalized `x`,`y` (the V1 struct already has the fields; the wording only lists them for mouse move and button events) | Adopt. The UI uses the wheel position when present and falls back to the last pointer position |
| CE-09 | S01 review | Mouse button `code` ordinals: 1 left, 2 right, 3 middle, 4 and 5 extra buttons; the host owns the mapping from platform buttons | Adopt |
| CE-10 | S01 review | Pairing across capture transitions: a make consumed by the runtime has its matching break consumed even after CANCEL or capture loss, and the host must not deliver an orphan break for a consumed make | Adopt. The ClickGUI keeps a bounded consumed-make ledger across CANCEL and close |
| CE-07 | S02 | Status of a coalesced `request_frame` | `MOTCHI_RT_OK` (accepted and merged into the pending slot); `DROPPED` stays reserved for intentionally discarded input |

## Session log

| Session | Agent / model | Branch and head | Result |
| --- | --- | --- | --- |
| S00 | developer · Opus 5.5 (one rate-limit interruption, resumed) | `feature/FND-01-02-foundation` `d51fc38` | Accepted. Lead rerun PASS (Debug/Release CTest 11/11, `go test` all packages, selftest 26/26). CI run 46221578782 green, 9/9 jobs. Merged into integration. |
| S03 | developer · Sonnet 5.5 | `feature/MOD-01-02-model-config` `75ee465` | Accepted after a lead portability fix. Lead rerun PASS (CTest 22/22 ×2). CI run 46225831200 green. Merged into integration. |
| S02 | developer · Opus 5.5 (two rate-limit interruptions, resumed), review and fixes by Codex `gpt-6.2-sol` medium | `feature/GFX-01-02-renderer` `19aa559` | Accepted after CI found a hosted-WARP SEGFAULT. Codex read-only review returned REWORK (3 P0, 3 P1, 1 P2); two P0 confirmed by the lead and fixed by Codex, one accepted as residual risk R-S02-1. Lead found one more gap (unguarded `retired_` overwrite), fixed by Codex. Lead rerun PASS (CTest 96/96 ×2), CI run 46271499904 green. Merged into integration. |
| S01 | implementation, review and fixes by Codex `gpt-6.2-sol` medium (one usage-limit interruption, resumed in the same session) | `feature/UI-01-02-clickgui` `164686e` | Accepted. Codex read-only review returned REWORK (3 P1), fixed by Codex. The stored-hash pixel test proved environment-bound (sandbox account vs interactive session rasterize fonts differently, A-replay equals product in both), so it was replaced by the in-environment `warp.pixel-parity` lane (BLOCKED exit 3 without reference or toolchain). Lead rerun PASS (CTest 100/100 ×2, 67/67 CI preset, selftest 32/32, deps/paths/cmake-graph 0 violations). CI #14 green, first hosted run of the direct-link cmake-graph gate. Merged into integration. Open: independent approval of the capture profile for the pixel lane. |
| Errata | Codex `gpt-6.2-sol` medium | `feature/CONTRACT-runtime-v1-errata` `a2e6ca9` | Accepted. CE-01 … CE-10 applied as Errata 1.0.1 (wording only, `contracts/runtime/RUNTIME_V1.md`, `fixtures/errata-v1.0.1.txt`, ADR-003 note). CI #16 green, merged at `6df1c14`. CI triggers only on `feature/**`, `integration/**`, `fix/**` branches. |
| S04 | implementation by Codex `gpt-6.2-sol` medium, review by `gpt-6.2-sol` read-only, fixes by `gpt-6.2-sol` | `feature/HOST-01-02-host` `62a6ebf` | Accepted. Review REWORK (6 P1, 1 P2: release lost on resize/overflow, consumed-make poisoning, initialize failure cleanup, retained settings snapshot, concrete quarantine tests), all fixed. The full-image lane flaked 1 in 4 and then stalled on a DWM-counter gate; settle logic rewritten, 50/50 PASS in the interactive session. Lead rerun PASS (CTest 117/117 ×2, 81/81 CI preset). CI #18 green. Merged at `b5372f4`. Open: real game (OD-01), mixed DPI, IME, fullscreen. |

| S05 | Luna draft, Sol review (REWORK 1 P0 + 5 P1), Sol fixes (high), lead completed the dependency step | `feature/REL-01-02-release` `c591569` | Accepted. go-tuf v2.6.0 approved as the TUF provider (LD-11), 12-module allowlist, CI uses the Go proxy (the workflow had `GOPROXY=off`). Lead rerun PASS, CI #22 green. Merged at `1a7e1c6`. Q10 composed gate BLOCKED until S06/S07/S09. |
| Docs | Sol steward task | integration `8345900` | 35 documents reconciled with the final owner decisions; report `docs/development/OWNER_DECISION_RECONCILIATION.md`. |

### Active work (local WIP checkpoints; not accepted, merged or pushed)

Worktrees are under `%USERPROFILE%\Documents\Motchi-worktrees\`. These checkpoints record local draft progress only.

| Session | Worktree / branch / base | State |
| --- | --- | --- |
| S08 startup UX | `feature/UX-01-02-startup` | Round 3 done at WIP `c990caf`; V2 alignment not yet accepted. |
| S06 provisioning | `feature/PRV-01-02-provision` | V2 alignment not started. Launch remains disabled; exact-image execution and authenticated helper binding are BLOCKED. |
| S07 Discord service | `feature/SVC-01-03-service` `f0faf8c` | Sol fix for eight P1 findings resumed after a Codex usage-limit interruption at 01:08; owner reset the limit around 01:10. |
| OD-09 overlay lifetime | `feature/HOST-OD09-overlay-lifetime` `f105763` | Sol re-review queued last; lead verification and re-review remain. |
| S02 idle wakeup (R-S02-2) | `fix/S02-idle-wakeup` | Sol investigation queued after the S06 re-review. Determine product vs test cause; do not weaken the idle-overhead acceptance. |

### Known pitfalls (learned the hard way, do not repeat)

- OD-09 is ACCEPTED: the root cause was a fixture defect in owner topmost-promotion timing, not a product defect. Lead rerun PASS: Debug/Release non-hw 81/81, interactive `gpu-hw` 40/40, selftest 32/32, deps/paths 626 inputs, cmake-graph 52, zero violations; standalone non-topmost-owner lane PASS. CI #34 green at `358b1ab`, merged `b3e81fc`. Monitor migration, DPI, focus and minimize real transitions remain NOT_RUN; game remains BLOCKED. A hidden/background hardware-lane run is BLOCKED (exit 3): these lanes require a foreground interactive session. Hosted CI does not run `gpu-hw`, an explicit coverage gap.

- **One Sol at a time.** I once started five. Queue Sol work in a single script.
- Check the Codex output BEFORE telling the owner something is done. A Codex run that stops at the usage limit exits with a normal-looking code. Look for `hit your usage limit` in the log.
- Verify claims in reviews against the code before ordering fixes; Codex sandboxes lack git, cannot download Go modules and have different font rasterization than the interactive session. A BLOCKED lane is not a PASS.
- CI triggers only on `feature/**`, `integration/**`, `fix/**`. A branch named `contract/...` never runs CI. The workflow once had `GOPROXY=off`, which broke the first external Go module.
- A full-suite lead run under parallel agent load is not a clean signal for timing tests; rerun the failing test alone and treat repeated load failures as a finding (R-S02-2).
- Reviews that read 3 P1 and 2 P2 findings do not need a second full Sol review of the fixes unless the fix touched concurrency, security or lifecycle; then re-review.
- Edit tracked docs only with the file tools; PowerShell round trips corrupt UTF-8. Never put the Discord webhook URL or any token into the repo, orders, logs or memory.
- The lead session accumulated too many details and got sloppy (owner feedback 2026-11-29). A fresh lead should read this file, the status dashboard and `OWNER_DECISIONS.md`, and keep each order small and checkable.

### Machine-local resume material (outside the repo)

`%LOCALAPPDATA%\MotchiTools\lead\LEAD_RESUME.md` and the scripts next to it: `motchi-env.cmd` (vcvars + toolchain), `lead-verify2.cmd` (full C++ verification), `go-verify.cmd`, `run-luna.ps1`, `run-review.ps1`, `run-fix.ps1` (templates `codex-luna-template.md`, `codex-review-template.md`, `codex-fix-template.md`), `watch-codex-limit.ps1`, `launch-*.ps1`, `sol-queue.ps1`. Reviews and fix reports of this round are in the lead scratchpad (`review-s0*.out.md`, `fix-s0*.out.md`); the verbatim Sol findings were folded into the table above.

## Roadmap adjustments 2026-11-30

- S13a is an early, read-only OD-01 feasibility review of existing PoCs against first-execution trust and host approval. Sol review returned REWORK; revised draft `77fbdb5` on `docs/OD01-feasibility` awaits final Sol review and lists five decisive experiments. OD-01 remains technically unresolved; this review authorizes no implementation or QA.
- Startup/Pipe V2 and HTTP V2 are accepted for owned standalone QA after six Sol passes and five independent reviews (final ACCEPT WITH EDITS; P2 edits applied); merged at `ac563b2` and `77b6767`, CI #31/#33 green, 679 Go contract tests, with V1 bytes frozen. Live browser/provider qualification is NOT_RUN. The Discord portal is configured with redirect `<public base>/v2/sessions/discord/callback`.
- CI discovers and tests every Go module from `build/ci/foundation/go-modules.txt` (`8a50b09`, CI #30 green).
- S09a starts once S06/S07/S08 compose on the amended contract. It exercises one allowed signed startup, one zero-byte denial, one cancellation and a second fresh download. It is not acceptance; full S09 matrix, evidence and independent review remain required.
- S07 progress: A (config loader, stale reservations) and A2 (V2 admission, golden replay) are done at WIP `a72f114` / `1c69d6d`; A3 (browser login provider side) is handed to Sol. A4 sessions/refresh/me/admin routes and B audit/inventory remain. S06 V2 alignment has not started; S08 round 3 is done at WIP `c990caf`. Nothing in S06/S07/S08 is accepted.
- S07 follow-up is composed service qualification: normal startup (four metadata requests and one artifact request) under production-shaped default admission limits; abusive callers exhaust only their own bucket, with per-account/device/source keys and F-01 attempt charging; durable mandatory security/admin audit that fails closed; routine telemetry outside the serialized hash-chain transaction; retain per-request artifact spool/re-hash until immutable inventory bytes are bound and verified at snapshot activation. Per-request authorization and zero-byte denial remain unchanged.
- Maintain one evidence record per revision, with targeted checks during development and complete applicable suites only at integration and final-artifact boundaries. Do not rerun unchanged verification; run timing and hardware lanes on suitable hardware. Independent review and exact-SHA CI remain mandatory. The dashboard uses one line per session pointing to its handoff/evidence record.

## Next action

The owner resumed the campaign on 2026-11-30. Continue in this order (staffing per the operating rules above):

1. Complete S07 A3 (browser login provider side; handed to Sol).
2. Complete S07 A4 (sessions, refresh, `/me` and admin routes).
3. Complete S07 B (audit and inventory).
4. Align S06 to V2; keep launch disabled until exact-image execution and authenticated helper binding are proven.
5. Align S08 to V2.
6. Run Sol reviews, then accept S06, S07 and S08 one by one with full verification at each acceptance boundary. Nothing in those sessions is accepted yet.
7. Run S09a: one allowed signed startup, one zero-byte denial, one cancellation and a second fresh download. Record it as an early integration slice, not acceptance.
8. Complete S07 composed qualification: production-shaped admission/request-budget checks, per-caller buckets and F-01 charging, durable fail-closed security/admin audit, routine telemetry outside the serialized hash-chain transaction, immutable inventory snapshot verification before any spool/re-hash removal, unchanged per-request authorization and zero-byte denial. CI now covers all Go modules; keep that coverage current.
9. Run the full S09 matrix with evidence and independent review.
10. Run S10 and S11, then S12. Resolve the S02 idle-wakeup investigation on a suitable quiet machine.
11. Finish S13a final Sol review. Run S13 only after S13a has a result, the host is approved and independent review is complete; retain exact-artifact QA and supported-bootstrap gates.
12. Run campaign-scoped S14 validation.
13. Complete final integration review and full relevant verification, preserve evidence, merge `integration/autonomous-dev` into `main` under owner decision A, verify healthy `main`, then clean up branches under decision C. Do not merge incomplete work. Public production distribution remains NO-GO; Beta/Stable publication is owner-only.

Owner action: log in to Discord in Chrome when the S07 shape is stable for live checks. Until then S07 uses the deterministic fake `DiscordClient`; live Discord is NOT_RUN. The existing CT 600 Tailscale Funnel domain is sufficient for campaign development, integration and QA. A dedicated VPS, purchased domain, website, forum and public production infrastructure are out of scope and are not blockers. Keep the backend endpoint configurable for later migration.
