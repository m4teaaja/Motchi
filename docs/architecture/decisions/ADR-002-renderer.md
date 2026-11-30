# ADR-002 · Retain DirectComposition and D3D12

**Status** · Recommended. Product fullscreen and game integration coverage remains open. Amended 2026-11-29 with research evidence: the audited A renderer ran over Minecraft 26.3 within one research profile. This approves no game host.

Motchi's output is driven by dirty layers and animation deadlines. D3D12 resources stay on one render owner, with an event-driven wait, bounded/coalescing input, 64-byte instances, batched draw list and a bounded DirectWrite glyph atlas. The composition backend owns its premultiplied swap chain and waits before frame-buffer reuse. It keeps the hidden surface warm, releases it under time or memory pressure, and recreates it after display/device loss. Keep these mechanics and the theme metrics, repaint/layout split, clipping and capture, with narrowly scoped portability and lifecycle changes. Adapt resource and window ownership for the Motchi-owned host before considering game support.

The research GL 3.3 adapter executes against the game's context, saves and restores host GL state, and was exercised with faults and fullscreen on one reference profile. It couples scheduling and resource lifetime to the host's context and would require rewriting the native graphics primitives and text/invalidation pipeline. Capped and uncapped research measurements do not compare directly with the native harness. A generic renderer abstraction or dual pipeline would add scope and force two sets of lifecycle and visual baselines. Defer either until a supported platform or documented fullscreen requirement justifies it.

P1 qualifies focus-loss, minimize/restore, mixed DPI, resizing, display changes, GPU reset, OOM backoff, fence timeout, hit tests, batch count and compositor latency. Score borderless and game fullscreen separately when approved. True exclusive fullscreen remains outside the commitment until measured. Use normal capture behavior and no visibility suppression from recording.

**Amendment · 2026-11-29 (research evidence).** B Session 02G compiled the audited A `gfx/` and `overlay_window` sources byte-identically and ran them inside a live Minecraft 26.3 process through an unapproved research harness, on one Windows 11 / Temurin 25 / RTX 4060 Ti / 96 DPI profile. Within that scope, the following were verified:

- The composition swap chain presented over the game's OpenGL window in windowed, resized and borderless fullscreen modes, and stayed aligned with game content.
- One draw batch at the display's 60 Hz, with normal capture visibility.
- Idle-confirmed GPU release and thread join before the host window was destroyed.
- 0.00–0.03 ms added game frame time, indicative only.

In exclusive fullscreen the overlay was composed, but alignment for moving content is unverified, because the capture disagreed with game state. In-game device loss, fence timeout and OOM were not run. Carried requirements:

- Score borderless and exclusive separately with frame-accurate capture.
- Qualify device-loss recovery in game as well as in P1.
- The overlay window ignores external `WM_CLOSE` and is never chosen as the process main window.

Exclusive fullscreen remains outside the commitment pending OD-07. [Findings](../../research/NATIVE_GAME_INTEGRATION_FINDINGS.md) · [Native audit](../../research/SOURCE_REPOSITORY_AUDIT.md) · [Composition swap-chain API](https://learn.microsoft.com/en-us/windows/desktop/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforcomposition)

## Amendment 2026-11-29

OD-07 targets Windows 10/11 x64, Java 25, Minecraft 26.3, common launchers, NVIDIA/AMD/Intel, windowed and borderless modes, multi-monitor and DPI scaling. Exclusive fullscreen is optional if reliably achievable. Claim only configurations with qualifying evidence. Under OD-09 the runtime owns overlay lifetime for the whole Minecraft session independently of ClickGUI visibility. Opening or closing the ClickGUI cannot start, stop, suspend or destroy rendering. Diagnostic rendering, transitions, shutdown cleanup and overhead must satisfy [Q04/Q14/Q15](../../quality/TEST_STRATEGY.md). This amendment supersedes the earlier pending OD-07 wording.
