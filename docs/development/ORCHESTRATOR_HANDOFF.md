# Orchestrator handoff

Resume point for a lead architect taking over the autonomous campaign. Read [AGENTS](../../AGENTS.md), [PLAN](../../PLAN.md), the [status dashboard](AUTONOMOUS_DEVELOPMENT_STATUS.md) and this file, then continue from **Next action**. Machine-local locations are written with environment variables. No absolute workstation path belongs in tracked files.

## Operating rules

- One implementation agent at a time, plus at most one read-only researcher. Developers do not spawn agents.
- Each session works in its own worktree under `%USERPROFILE%\Documents\Motchi-worktrees\<branch-slug>` and branches from the current `integration/autonomous-dev` head.
- The lead reviews the diff, reruns the claimed tests, checks the GitHub Actions run for the exact head SHA, then merges with `--no-ff` into `integration/autonomous-dev` and pushes. Never push to or merge into `main`, never force-push.
- Commits use repository-local `m4teaaja` identity and the noreply email. No AI attribution or co-author trailers, whatever a tool default suggests.
- References are read-only. Locate them through `MOTCHI_REFERENCE_A` (native Motchi, MIT, copy with notice + path/digest provenance) and `MOTCHI_REFERENCE_B` (staged research runtime, OD-06: never copy). On this workstation they are the `Motchi` folder on the desktop and `Documents\Single-Argument-JVM-Native-Runtime`.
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
| LD-05 | Negative CI evidence uses throwaway branch `fix/S00-ci-gate-negative-probe` (a deliberate workstation-path file). It is never merged. Delete it only with owner authorization. |

## Contract errata queue (Runtime V1.0 wording, no ABI change)

Collected from consumer sign-off. Apply them in one steward amendment with golden fixtures and an ADR-003 note once the S02 and S04 consumers have reviewed them. Until then, implementations follow the lead position.

| ID | Source | Clarification | Lead position |
| --- | --- | --- | --- |
| CE-01 | S03 | `create_info.data_root` allows 1,024 bytes; a runtime may impose a stricter, documented limit and return `E_INVALID_ARGUMENT` | Standalone `ScopedRoot` accepts drive-letter absolute paths up to 160 characters; S04 hosts supply a conforming root. Long-path support deferred |
| CE-02 | S03 | `frame_sample.frame_index` starts at 1 or higher | Adopt |
| CE-03 | S03 | Whether a new surface generation resets the frame counter | Reject the reset: the host frame counter is per instance and independent of surface generations |
| CE-04 | S03 | `MOTCHI_RT_SAMPLE_SYNTHETIC` samples are rejected unless the profile is `STANDALONE_DEV` | Adopt |

## Session log

| Session | Agent / model | Branch and head | Result |
| --- | --- | --- | --- |
| S00 | developer · Opus 5.5 (one rate-limit interruption, resumed) | `feature/FND-01-02-foundation` `d51fc38` | Accepted. Lead rerun PASS (Debug/Release CTest 11/11, `go test` all packages, selftest 26/26). CI run 46221578782 green, 9/9 jobs. Merged into integration. |
| S03 | developer · Sonnet 5.5 | `feature/MOD-01-02-model-config` `75ee465` | Accepted after a lead portability fix. Lead rerun PASS (CTest 22/22 ×2). CI run 46225831200 green. Merged into integration. |
| S02 | developer · Opus 5.5 | `feature/GFX-01-02-renderer` | in progress |

## Next action

Wait for the S02 handoff, review it, then launch S01 (Sonnet 5.5). Edit tracked docs with file tools only, because PowerShell `Get-Content`/`Set-Content` round-trips corrupt UTF-8.
