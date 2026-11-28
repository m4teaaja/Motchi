# Orchestrator handoff

Resume point for a lead architect taking over the autonomous campaign. Read [AGENTS](../../AGENTS.md), [PLAN](../../PLAN.md), the [status dashboard](AUTONOMOUS_DEVELOPMENT_STATUS.md) and this file, then continue from **Next action**.

## Operating rules

- One implementation agent at a time, plus at most one read-only researcher. Developers do not spawn agents.
- Each session works in its own worktree under `C:\Users\mateaaja\Documents\Motchi-worktrees\<branch-slug>` and branches from the current `integration/autonomous-dev` head.
- The lead reviews the diff, reruns the claimed tests, then merges with `--no-ff` into `integration/autonomous-dev` and pushes both branches. Never push to or merge into `main`, never force-push.
- Commits use repository-local `m4teaaja` identity and the noreply email. No AI attribution or co-author trailers.
- Reference A (`C:\Users\mateaaja\Desktop\Motchi`) and B (`C:\Users\mateaaja\Documents\Single-Argument-JVM-Native-Runtime`) are read-only. A is MIT and may be copied with notices and path+digest provenance. B may not be copied (OD-06).

## Machine toolchain (this workstation)

Git is not on PATH. Use `C:\Users\mateaaja\AppData\Local\GitHubDesktop\app-3.7.1\resources\app\git\cmd\git.exe`. Git Credential Manager is configured for push.

| Tool | Location | Identity |
| --- | --- | --- |
| MSVC | VS Build Tools 2022 17.14.37906.3, `VC\Tools\MSVC\14.44.35207` | cl 19.44 |
| Windows SDK / FXC / DXC | `C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64` | 10.0.26100.0 |
| CMake / Ninja | `BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\{CMake\bin,Ninja}` | 3.31.6-msvc6 / 1.12.1 |
| Go | `%LOCALAPPDATA%\MotchiTools\go1.27.4\go\bin` | go1.27.4 windows/amd64, zip SHA-256 `178ab989…1e7e` (go.dev) |
| gitleaks | `%LOCALAPPDATA%\MotchiTools\gitleaks-8.30.1` | 8.30.1, zip SHA-256 `d29144de…fc4e` (release checksums) |

Not present: GitHub CLI, Python, Docker, WSL, PostgreSQL. The owner authorized installing required tools on 2026-11-29.

## Lead decisions

| ID | Decision and rationale |
| --- | --- |
| LD-01 | Integration branch `integration/autonomous-dev` from `origin/main` `ceef719`. The 02G findings branch `e17acd5` was merged (`5e79cb2`) because S02/S04/S13 prompts and ADR-002/003/004 depend on its amendments. `main` is untouched pending owner review. |
| LD-02 | Sessions run sequentially because only one implementation agent may be active: S00 → S01 → S02 → S03 → S04 → S05 → S06 → S07 → S08 → S09 → S10/S11 → S12. S13 and S14 are BLOCKED on owner approvals. |
| LD-03 | Developer tools installed user-locally from official sources with checksum verification. S00 selects and records the final pinned versions. |

## Session log

| Session | Agent / model | Branch | Result |
| --- | --- | --- | --- |
| S00 | developer · Opus 5.5 | `feature/FND-01-02-foundation` | in progress |

## Next action

Wait for the S00 developer handoff (`docs/handoffs/S00.md`), review it, rerun its tests, merge into integration and launch S01.
