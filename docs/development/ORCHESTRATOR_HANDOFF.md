# Orchestrator handoff

Resume point for a lead architect taking over the autonomous campaign. Read [AGENTS](../../AGENTS.md), [PLAN](../../PLAN.md), the [status dashboard](AUTONOMOUS_DEVELOPMENT_STATUS.md) and this file, then continue from **Next action**. Machine-local locations are written with environment variables. No absolute workstation path belongs in tracked files.

## Operating rules

- One agent at a time (implementation or review). Agents do not delegate further. The lead is Claude Sonnet 5.5 (owner instruction 2026-11-29, supersedes the earlier Opus lead).
- **Codex first (owner instruction 2026-11-29).** Every suitable work package, review and targeted fix goes to the local ChatGPT-signed-in Codex CLI before any Claude subagent: `codex exec -C <assigned worktree> --model gpt-6.2-sol -c model_reasoning_effort=medium --sandbox read-only|workspace-write --color never -o <last-message file> -` with the order on stdin. `read-only` for reviews, `workspace-write` for implementation. High reasoning only for a concrete hard defect. **All Astra models (`gpt-6.2-astra`, `gpt-6-astra`) are forbidden**, also for reviews and escalations. A red test or CI failure becomes a targeted Codex follow-up. A Claude Sonnet 5.5 subagent takes over only after Codex explicitly reports its usage limit or fails a targeted availability check, and then continues from the last committed state in the existing worktree. Each order carries session ID, base SHA, allowed paths, file references and acceptance criteria. The lead does not start the next agent until the current one has finished or its abort is confirmed.
- Codex binary: the desktop app bundles `codex.exe` under `%ProgramFiles%\WindowsApps\OpenAI.Codex_*\app\resources\`. It is not on PATH. Its login lives in `%USERPROFILE%\.codex`, whose `auth.json` the lead never reads or copies. Prompt files are written to the scratchpad, not the repo.
- Each session works in its own worktree under `%USERPROFILE%\Documents\Motchi-worktrees\<branch-slug>` and branches from the current `integration/autonomous-dev` head.
- The lead reviews the diff, reruns the claimed tests, checks the GitHub Actions run for the exact head SHA, then merges with `--no-ff` into `integration/autonomous-dev` and pushes. Never push to or merge into `main`, never force-push.
- Commits use repository-local `m4teaaja` identity and the noreply email. No AI attribution or co-author trailers, whatever a tool default suggests.
- References are read-only. Locate them through `MOTCHI_REFERENCE_A` (native Motchi, MIT, copy with notice + path/digest provenance) and `MOTCHI_REFERENCE_B` (staged research runtime, OD-06: never copy). On this workstation they are the `Motchi` folder on the desktop and `Documents\Single-Argument-JVM-Native-Runtime`.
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
| LD-02 | Sessions run sequentially because only one implementation agent may be active: S00 → S01 → S02 → S03 → S04 → S05 → S06 → S07 → S08 → S09 → S10/S11 → S12. S13 and S14 are BLOCKED on owner approvals. |
| LD-03 | Developer tools installed user-locally from official sources with checksum verification. S00 recorded the pinned versions in `build/toolchains/toolchain-lock.json`. |
| LD-04 | S00 accepted with its six decisions (handoff "Design decisions"). Unmigrated A core files are assigned: `core/thread` and `core/log` to S02 (S00 contract review), `core/json` to S03. Core/platform seam tests stay in `tests/contract/foundation/` until a `tests/unit/` owner exists. |
| LD-06 | P1 order is S03 → S02 → S01 → S04, replacing the numeric order in LD-02. S00 froze only core/platform primitives, and A's UI widgets include the settings model (`app/setting.h`, S03) and the draw list/text system (`gfx/`, S02). S01 visual baselines also need the renderer. Running the producers first lets S01 port widgets onto real seams instead of inventing them. The PLAN allows any order among S01–S03. |
| LD-07 | Steward-granted scope additions: each P1 session may add only its own `add_subdirectory` lines to the root `CMakeLists.txt`. S03 may add A `core/json` to `client/runtime/core/` (with NOTICE-A provenance); S02 may add A `core/log` and `core/thread` there. `build/ci/foundation/policy.json` changes go to the lead as proposals. |
| LD-08 | S03 accepted with its decisions 3 (future-schema config read-only until an explicit migrate that copies it aside first) and 4 (preset delete moves to `.bak`). Lead fix `75ee465` made `json::Value` portable to clang/libstdc++ after CI run 46225395316 failed. The persistence worker joins rather than detaches on destruction. S04 must therefore quarantine, never destroy, a worker whose bounded `stop()` returns false. |
| LD-09 | S02 accepted. Steward applied S02 diffs 1–2 (`38f1b72`): the CI test preset excludes CTest label `gpu-hw` explicitly, because hosted runners have no GPU. The hardware lane is a local gate recorded per session, and a run without an adapter exits BLOCKED and fails rather than skipping. Diffs 3–4 (shader helper into `build/toolchains`, platform ownership of the pinned thread) are deferred to S11. Also accepted: more than 5 device losses in 120 s disables the overlay, and a stop whose GPU work never drains keeps resources alive and reports QUARANTINED, never freeing them. The overlay window is owned by the host window, which fixes the 02G main-window selection but joins the input queues of the render and host threads. Accepted for the Motchi-owned standalone host only: S04 must measure host input latency during a render-thread GPU stall, and S13 must re-decide for any game host. |
| LD-10 | S01 found that `foundationcheck cmake-graph` reads CMake's flattened target dependencies and so reports UI→platform for the legal chain UI→gfx→platform. The lead accepts the build-owner patch: a flattened forbidden edge is exempt only when the same configure's `--graphviz` direct-link graph shows no direct link and an allowed multi-hop path. The graph file is mandatory in the CI path (fail closed), and a deliberate direct edge is the negative control. Codex applies it under steward grant LD-10 (build/ci/foundation and the Windows configure step of ci.yml). Also decided: the ClickGUI discards uncommitted HEX/transient edits on CANCEL but keeps A's commit-on-blur otherwise, and the A tooltip and fade quirks are retained and documented. |
| LD-05 | Negative CI evidence uses throwaway branch `fix/S00-ci-gate-negative-probe` (a deliberate workstation-path file). It is never merged. Delete it only with owner authorization. |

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

## Next action

1. **Model split (owner, 2026-11-29 evening):** `gpt-6-luna` (reasoning high) writes first drafts, up to three in parallel in disjoint worktrees; `gpt-6.2-sol` reviews read-only and fixes (medium, high for a hard defect); Astra stays forbidden. Pattern per session: Luna draft, Sol review, lead verifies claims, Sol fixes in one bundled order, lead reruns everything, commits, pushes, CI on the exact SHA, merge.
2. **LD-11:** TUF provider for S05 is `github.com/theupdateframework/go-tuf/v2` pinned at v2.6.0 (Apache-2.0); `externalGoModules` may list exactly the modules the tidy go.mod resolves, nothing else. Needs the dependency review in the S05 handoff. This is a reviewable steward decision, not owner approval of OD-08 (key custody stays open).
3. In flight: S05 fixes (Sol, high), S07 and S08 drafts (Luna). Then S06 after S05, S09 after S04–S08. Edit tracked docs with file tools only, because PowerShell `Get-Content`/`Set-Content` round-trips corrupt UTF-8.
