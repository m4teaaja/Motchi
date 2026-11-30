# Native game integration research findings · B Session 02G

**Date** · 2026-11-29. **Status** · Research evidence only. It answers factual questions that P00 left open about running A's native renderer against the real target game. It approves no entry point, host interface, game hook, module scope or support claim. Canonical Stage 0/G2 and G4 remain **BLOCKED / NO-GO**. Verified native provisioning (the PoC's "Milestone B") remains unresolved, OD-01 is decided but technically unresolved, the game lanes of Q14/Q15 and P8 stay **BLOCKED**, and production stays **NO-GO**.

## What ran and how far it applies

Reference B Session 02G loaded a native DLL into Minecraft Java 26.3 through an explicit `-javaagent`. The agent pinned the DLL by SHA-256 and inserted calls at the start of `Minecraft.renderFrame(Z)V` and `Minecraft.close()V`. A read-only adapter on the render thread sampled the camera and QA-named test mobs, then published a bounded snapshot to a native overlay thread. That thread drew boxes, labels and an FPS/status HUD with **A's renderer, compiled unmodified**. Every launch used a new disposable Prism instance with a copied single-player world, and no primary installation changed. Five launches ran (QA-03 … QA-07). QA-06 and QA-07 completed the full scripted matrix, and QA-07 is the reference run.

- **Not a product startup.** The javaagent and class transformation are a research harness. They are the "unapproved game hooks" and "transformation" that [AGENTS](../../AGENTS.md) and [S13](../sessions/S13-approved-game-host.md) exclude, and they supply no supported startup proof under OD-01.
- **Not a product feature.** The entity overlay was a test payload for projection, timing and lifecycle. Initial product scope remains Motchi UI, benign demo modules and FPS Display. Nothing here proposes entity visualization for the product (OD-09).
- **One profile.** Windows 11 Enterprise LTSC 10.0.26100; Temurin 25.0.5.1+2; Minecraft 26.3 (LWJGL 3.4.3+4, SDL 3.4.14, OpenGL 3.3, NVIDIA 610.88); RTX 4060 Ti; one 1920×1080 monitor at 96 DPI and 60 Hz. No other OS, JDK, GPU, DPI or monitor configuration is covered.

## Source and evidence identity

The 11 A files compiled into the research DLL match the [audit](SOURCE_REPOSITORY_AUDIT.md#a-native-and-associated-docstools--184-files) fingerprints exactly: `core/{log,utf,color}.cpp`, `gfx/{gpu_device,composition_surface,renderer,draw_list,text_system}.cpp`, `gfx/shaders/ui.hlsl`, `overlay/overlay_window.cpp` and `agent/window_finder.cpp` (prefixes `73f76eecbd40`, `0d8768860d83`, `8f9ad948f2e0`, `f25e83cdb5f6`, `7303455dfe0a`, `ebfe22836b68`, `e51941caf001`, `f115cd09e6b6`, `4cd55237b71d`, `11f6eac78d2a`, `9ec5662416c5`). The renderer findings below therefore apply to the audited A bytes. Research DLL SHA-256: `ae431be2ca0fd4a643c068ff3e2a6da6f90c8e9d622002ddd3d781ae9a0dd5c0`.

B's Session 02G files are uncommitted additions to the working tree on top of HEAD `3aeae9946625fc26da666734322f2cb590fd6785`. They are outside the audited B inventory. This findings record uses these files as observations. It records no code import from B.

| B-relative path | SHA-256 prefix |
| --- | --- |
| `docs/poc/NATIVE_MINECRAFT_INTEGRATION.md` | `4aa1bf8612b9` |
| `evidence/native-entity/README.md` | `5af53157deb7` |
| `evidence/native-entity/NativeEntityVisualizationQA-07/summary.md` | `206a9e680d3a` |
| `evidence/native-entity/NativeEntityVisualizationQA-07/host-events.log` | `dc9ec1b5ce4a` |
| `evidence/native-entity/NativeEntityVisualizationQA-07/native.log` | `17ef4b51c0e1` |
| `evidence/native-entity/NativeEntityVisualizationQA-07/process-samples.csv` | `ef9369a27c45` |
| `evidence/native-entity/NativeEntityVisualizationQA-06/summary.md` | `48dbba87922f` |
| `evidence/native-entity/NativeEntityVisualizationQA-06/host-events.log` | `fff9a6871986` |
| `evidence/native-entity/NativeEntityVisualizationQA-06/native.log` | `e6800b594a98` |
| `evidence/native-entity/NativeEntityVisualizationQA-04/host-events.log` | `5fd8e5a40bb2` |
| `experiments/native-entity/overlay.cpp` | `c1a9b5f382aa` |

## Answers to open product questions

| # | Open question and where it is recorded | Research finding | Product status after this evidence |
| --- | --- | --- | --- |
| 1 | Can A's D3D12/DComp overlay coexist with the real game's presentation? [ADR-002](../architecture/decisions/ADR-002-renderer.md) "game integration coverage remains open"; [migration](../architecture/COMPONENT_MIGRATION.md) composition/overlay row | Yes, on this profile. A's `GpuDevice` chose the adapter driving the game's monitor. The premultiplied composition swap chain presented over 26.3's OpenGL window in windowed mode (854×480), after resizes to 1280×720 and 1600×900, and in borderless and exclusive fullscreen. Each overlay frame was one draw call at the display's 60 Hz. Buffer growth reallocated only after a confirmed idle wait. Hiding on foreground loss or minimize, following A's `OverlayHost` policy, is implemented but was **not** exercised: the game kept focus throughout and the logs show `hides=0`. | The technical doubt that A's renderer can run beside 26.3's presentation is resolved for one profile. Game coverage still needs an approved host (Q14 BLOCKED). |
| 2 | Fullscreen modes. [OD-07](../OWNER_DECISIONS.md#od-07--supported-platforms) makes exclusive fullscreen optional if reliably achievable | **Borderless** (`fullscreen:true`, `exclusiveFullscreen:false`): the SDL window is 1921×1080 at (0,0), one pixel wider than the monitor, while the game framebuffer is 1920×1080. The overlay followed the window and boxes aligned with rendered content. **Exclusive** (`exclusiveFullscreen:true`): the client is 1920×1080 and covers the monitor, and DWM still composed the overlay. Stationary content aligned. However, in QA-06 and QA-07 a GDI capture showed the game image about 1.2 s of motion out of step with the game state used for the same overlay frame. The cause was not determined: either the capture is stale in exclusive mode or the game's exclusive presentation lags. | Exclusive mode is optional under OD-07 and remains unqualified. Score it only after a frame-accurate method (PresentMon/ETW or desktop duplication with frame markers) resolves the mismatch. |
| 3 | GPU resource retirement in a live process. [Audit](SOURCE_REPOSITORY_AUDIT.md) A rendering row: "GPU resource disposal needs confirmed retirement. Logs show harness scope only" | Seven clean teardowns in a running game: four via the `close()` hook and three as mid-run stops. In each, the idle wait completed, then the renderer, swap chain, DComp target and device were released on the owning thread, the window was destroyed and the thread joined, all in 19–44 ms. Stop and restart within one game session worked. The JVM shutdown backstop found nothing left to stop, and all five launches exited with code 0. Device-loss recovery, fence timeout and OOM were **not** exercised in game. | Supports A's retire-before-free design in a real host process. Q04 standalone acceptance in S02 is still required. |
| 4 | Overlay window robustness. GFX-02 / [S02](../sessions/S02-renderer.md); new finding | **A defect.** `OverlayWindow`'s window procedure passes `WM_CLOSE` to `DefWindowProc`. `Process.CloseMainWindow()` on the game process picked the visible topmost overlay as the "main window" and destroyed it while the renderer still used it. The research build subclasses the window to ignore `WM_CLOSE`. | S02 should ignore external close on the overlay window, avoid being chosen as the process main window, and add a Q04 case. |
| 5 | Host surface identity and dimensions. Runtime V1 `surface_changed` ([architecture](../architecture/ARCHITECTURE.md#runtime-v1)) | A's `window_finder` resolved the game HWND through SDL3's `SDL_GetWindowProperties` / `SDL.window.win32.hwnd`, found in the game's own SDL3 module (SDL 3.4.14). Framebuffer and client size matched in windowed modes. Borderless differs by one pixel (1921 vs 1920). | The runtime should map from the host-published physical client size for each generation and tolerate small framebuffer/client differences. The lookup itself stays **RESEARCH_ONLY** under the migration matrix pending supported host-interface proof and review. |
| 6 | Re-entrancy of frame-driven callbacks. Runtime V1 "functions schedule bounded work without re-entering runtime"; F-02/RUN-03 ([threat model](../security/THREAT_MODEL.md)) | In 26.3, world open (`WorldOpenFlows.openWorld`) and save/disconnect render **nested frames** while they run. A frame-start callback that started a world load re-entered itself, opening the world recursively until a StackOverflowError broke integrated-server start (QA-04). The fix was a non-reentrant guard plus deferring game operations to the client task queue. | Any approved host adapter must deliver frame and surface events non-reentrantly, by dropping or deferring nested callbacks, and must never invoke blocking game operations from a frame callback. Candidate Q03/Q14 case. Contract wording goes to the S00 steward. |
| 7 | Game FPS versus overlay refresh. Runtime V1 `frame_sample`; MOD-01 "no bogus overlay FPS display" | The uncapped game ran at 1,045–1,155 fps while the overlay presented at 60 Hz. A correct FPS readout needed the game's own counter and frame interval. A sample taken at frame start describes the previously presented frame. | Confirms the existing rule. No change. |
| 8 | Game frame-time overhead of A's renderer. [Performance budgets](../quality/PERFORMANCE_BUDGETS.md#historical-evidence): A harness "omit[s] the current partner game's frame-time overhead" | Single 10 s phases, uncapped, 854×480, static camera, two runs. The overlay added 0.00–0.03 ms per game frame (within run-to-run variation). The overlay thread used 0.30–0.32 ms CPU and 6.7–7.0 µs GPU per 60 Hz frame. Overlay-owned GPU memory was 6.4 MB at 854×480 and 19.4 MB after buffers grew to 1920×1080. The research Java sampling path (not a product component) added 0.04–0.05 ms per frame. p99 frame time (about 2.1 ms) was unchanged from the hook-only baseline. | Indicative only, not Q15: there was no 30-run paired protocol, no matched vanilla launch and no ClickGUI workload. Recorded as historical evidence. |
| 9 | AFK and focus throttling. Performance protocol "prevent AFK throttling from masking intended active comparisons" | In 26.3, the default `inactivityFpsLimit:"afk"` capped an unattended run at 30 fps after about 30 s, invalidating QA-05's perf phases. The default `pauseOnLostFocus:true` pauses single-player on focus loss. View bobbing (`bobView`) changes the projection matrix. | Q14/Q15 lanes should set these explicitly per lane and validate AFK separately. |
| 10 | Normal capture visibility. ADR-002 "normal capture behavior"; AGENTS "no capture suppression" | The overlay appeared in ordinary GDI desktop captures in windowed, borderless and exclusive modes. | Consistent with the requirement. |
| 11 | Reusing B's research native bootstrap ABI. [ADR-003](../architecture/decisions/ADR-003-runtime.md) rejects the native ABI as written; architecture "no exported JNI/FFM boundary" | Loading the research DLL through B's signed native bootstrap would need four changes. First, an MN ABI v1 descriptor. Second, a new contract for game hooks and adapter classes, such as JVMTI ClassFileLoadHook acquired during OnLoad. Third, a blocking shutdown or a no-unload outcome, because the bootstrap calls `FreeLibrary` after `shutdown()` while a render thread may not have stopped. Fourth, a signed manifest entry. | Supports ADR-003. B's bootstrap stays historical. No product change. |

## Verified capabilities within the tested scope

These verdicts use the [test strategy](../quality/TEST_STRATEGY.md) classes. Research scope means the B 02G harness, the one profile above and the isolated single-player QA instances. Product scope means a gate on a Motchi artifact through an approved host. Every product-scope verdict is unchanged by this evidence.

| Capability | Research scope (B 02G) | Product scope |
| --- | --- | --- |
| Native module load and renderer initialization in the game process | **PASS** (hash-pinned DLL, wire-layout check, in-session restart) | Q14 BLOCKED (OD-01) |
| Game camera, viewport, FOV and frame identity read on the render thread | **PASS** (initialized-camera gate; FOV 105/45; four viewport sizes) | Q14 BLOCKED |
| World-to-screen alignment: windowed, resized, borderless, camera rotation, FOV | **PASS** | Q14 BLOCKED |
| World-to-screen alignment in exclusive fullscreen, moving content | **NOT_RUN** (capture disagreed with game state; unresolved) | Q14 BLOCKED |
| A D3D12/DComp presentation over the game (one batch, 60 Hz, normal capture visibility) | **PASS** | Q04 NOT_RUN (S02); Q14 BLOCKED |
| Lifecycle: stop before host window destruction, idle-confirmed GPU release, thread join, restart, world unload and reload, normal exit | **PASS** (7 teardowns, 5/5 exit 0) | Q03/Q04 NOT_RUN; Q14 BLOCKED |
| In-game device-loss recovery, fence timeout, OOM | **NOT_RUN** | Q04 NOT_RUN; Q14 BLOCKED |
| View bobbing, hurt tilt and nausea in projection | **NOT_RUN** (bobbing disabled) | Q14 BLOCKED |
| Game frame-time overhead | Indicative (single samples) | Q15 game lane BLOCKED |
| Verified native provisioning ("Milestone B") | **BLOCKED**, not implemented | Unresolved; see below |
| Canonical Stage 0 / G2 | Not attempted | **BLOCKED / NO-GO**, unchanged |

## Requirements carried forward

These are attached to existing work packages. No new phase or research round is added.

| Requirement | Carried to |
| --- | --- |
| **Never unload a native module while any thread it started, callback it registered or render work it owns can still run.** Unload is allowed only after a completed stop, joined threads, deregistered callbacks and retired GPU work. A quiescence timeout keeps the module loaded and quarantined, never `FreeLibrary`'d. B's native bootstrap violates this: it unloads after `shutdown()`. | ADR-003, ADR-004, architecture Runtime V1, threat model F-02/RUN-03, Q03; HOST-01/02 (S04), HOST-03 (S13) |
| Host frame and surface events are non-reentrant: nested frames during blocking game operations are dropped or deferred, and no blocking game operation is called from a frame callback. | ADR-003, Runtime V1, Q03/Q14; HOST-01/02, HOST-03 |
| Stop the runtime before the host destroys its window, then confirm GPU idle, release on the owning thread and join, within a bounded stop. | Runtime V1, Q03/Q04; GFX-02 (S02), HOST-03 |
| The overlay window ignores external `WM_CLOSE` and must not be selectable as the process main window. | Migration matrix, Q04; GFX-02 |
| In-game device-loss recovery, fence timeout and OOM backoff, in addition to the standalone Q04 cases. | ADR-002, Q04/Q14; GFX-02, HOST-03 |
| Exclusive fullscreen is scored separately from borderless, using frame-accurate capture (ETW/PresentMon or desktop duplication with frame markers). OD-07 makes it optional if reliably achievable. Claim support only after qualifying evidence. | ADR-002, OD-07, migration matrix, Q14; HOST-03 |
| Any world-aligned overlay content uses the presented frame's full projection, including view bobbing, hurt tilt and nausea, or is withheld while those effects are active. Initial screen-space scope (ClickGUI, FPS Display) is unaffected. | Q14; HOST-03 |
| Tolerate framebuffer and client size differences within a generation (borderless 1921 vs 1920). | Runtime V1; HOST-03 |
| Per-lane `inactivityFpsLimit`, `pauseOnLostFocus` and `bobView` settings, with separate AFK validation. | Performance budgets; PERF-02 (S10), HOST-03 |
| **Verified native provisioning stays unresolved.** An in-process native module may only arrive through the product's verified provisioning path (S05 TUF policy and S06 exact-byte staging and identity binding), extended to an approved host under OD-01 by ADR-004 amendment. It is never handled by implementing B's research bootstrap. | ADR-004, OD-01, PLAN P2/P8; S05/S06 for the standalone lane, HOST-03 for the host extension |

## Remaining product gates

- OD-01: complete secure supported startup, trusted first execution and independently reviewed host interface still need evidence.
- Verified native provisioning ("Milestone B") and canonical Stage 0: unresolved.
- Q14 and the Q15 game lanes: BLOCKED. P6 game lane and P8 acceptance: BLOCKED.
- Not measured: DPI other than 96, mixed DPI, multiple monitors or adapters, physical input and capture handover, soak and endurance, and other game or JDK patches.
- OD-06 permits relevant first-party reuse with file-level provenance. The unapproved adapter and out-of-scope entity visualization remain research-only.

## Product documents updated with this record

[PLAN](../../PLAN.md); [architecture](../architecture/ARCHITECTURE.md) Runtime V1 and compatibility; [ADR-002](../architecture/decisions/ADR-002-renderer.md), [ADR-003](../architecture/decisions/ADR-003-runtime.md), [ADR-004](../architecture/decisions/ADR-004-loader.md) and [ADR-007](../architecture/decisions/ADR-007-startup.md) amendments; [migration matrix](../architecture/COMPONENT_MIGRATION.md); [open decisions](../OPEN_DECISIONS.md) OD-01/07/09; [test strategy](../quality/TEST_STRATEGY.md) Q03/Q04/Q14; [performance budgets](../quality/PERFORMANCE_BUDGETS.md); [threat model](../security/THREAT_MODEL.md); [source audit](SOURCE_REPOSITORY_AUDIT.md) addendum; session prompts [S02](../sessions/S02-renderer.md), [S04](../sessions/S04-standalone-host.md), [S10](../sessions/S10-performance.md) and [S13](../sessions/S13-approved-game-host.md). The ADR amendments record requirements. The S00 contract steward codifies the Runtime V1 parts with golden fixtures when S00 runs.
