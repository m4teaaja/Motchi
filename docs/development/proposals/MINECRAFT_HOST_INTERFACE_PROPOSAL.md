# Minecraft host interface · architecture proposal

**Date** · 2026-12-05. **Status** · PROPOSAL, not approved. It implements nothing, changes no contract, policy, profile or gate, and does not solve OD-01 first entry ([bootstrap record](../../research/OD01_FINAL_DECISION.md)). `client/host/minecraft/` stays blocked until the owner approves a game profile and an independent review accepts it.

> **Owner decision 2026-12-05:** H2 is the preferred target for further specification and independent review, not H1 as recommended here. H1 is acceptable for synthetic tests only. D2 and D4 are answered with no residual process and no accepted faulty input forwarding. See [owner decisions](../../OWNER_DECISIONS.md). This approves no hook and no bootstrap mechanism.

## Question

How does a Runtime V1 host get surface, input, timing and shutdown facts for Minecraft 26.3 using only supported interfaces?

## Options

| | H1 · external companion host (recommended) | H2 · in-process adapter | H3 · third-party mod loader (Fabric, NeoForge) |
| --- | --- | --- | --- |
| Code inside the game process | None | Java adapter plus native runtime | Mod JAR plus native runtime |
| Interfaces | Documented Win32 | Documented JVM agent interfaces, applied to undocumented, version-specific game classes | The loader's events, which are third-party and need coverage checked per callback |
| Game modification | None | Class transformation or hooks | Loader and mod present; further hooks identified separately |
| Approval it needs | Session-long host process, new profile | Listed approval of each transformed method | Change to OD-01 or a separately proven temporary stock-launcher path |
| Game FPS and in-game state | Not available | Available (frame and close hooks shown in research) | Unverified |
| Maintenance per game version | Low | High | Medium |

Mojang states that [modding Java Edition is not supported](https://help.minecraft.net/hc/en-us/articles/360043038972-Mods-for-Minecraft-Java-Edition). H2 and H3 therefore rest on interfaces Mojang does not support. H1 relies on Windows interfaces only.

H2 and H3 each also need a separately proven OD-01 startup path or an explicit owner-approved change to OD-01, plus profile approval and independent host review.

## H1 · external companion host

The existing standalone launch path starts a verified, signed Motchi executable ([ADR-004](../../architecture/decisions/ADR-004-loader.md)). In H1 that process is the host and links the runtime statically, as the standalone host does today. It observes the game window from outside and never writes to it.

### Target surface and startup order

While startup is suspended (OD-01 step 3), Minecraft has no window yet. Runtime V1 needs a fixed target surface at `create`. The host therefore creates its **own anchor window** and passes that as `surface_handle`:

1. Create the anchor (unowned, hidden) and the runtime on it; publish a V1 `MINIMIZED` 0×0 snapshot without minimizing the Win32 window; reach readiness.
2. Report readiness to the startup shell; Minecraft resumes successfully, then the temporary loader exits (OD-01 steps 6 and 7; the resume itself belongs to the bootstrap design).
3. Find the game window later and mirror its client rectangle onto the anchor; publish each change with a new surface generation.
4. If no unique game window appears within a bounded time, or the game process ends, shut down.

Shutdown order: `request_stop`, confirmed `poll_stop`, runtime `destroy`, then anchor destruction and exit. On a stop timeout the instance is quarantined: the host keeps the anchor, process and callback context and keeps pumping.

| Anchor state | When | Window behaviour | Published to the runtime |
| --- | --- | --- | --- |
| Dormant | No bound game window, or not render-eligible | Hidden | `MINIMIZED`, 0×0. Hiding the owner does not hide its owned overlay, so the runtime withdraws it from this snapshot |
| Passive | Render-eligible, ClickGUI closed | Shown, layered click-through, no-activate | Game rectangle |
| Active | ClickGUI open | Shown, activatable and hit-testable | Game rectangle |

Failures before resume stay with the startup shell, are bounded, and offer exactly **Retry**, **Continue without Motchi** and **Exit** for recoverable failures (OD-05). The adopted [Startup V2](../../../contracts/startup/STARTUP_V2.md) contract already resolves an unattended host deadline to Continue without Motchi; H1 does not change it. After resume the host never blocks or suspends the game.

Because Motchi owns the target, `STOP_BEFORE_SURFACE_DESTROY`, `NO_UNLOAD_WHILE_ACTIVE` and `NON_REENTRANT_EVENTS` are expected to be assertable without changing V1.0; each must be verified by test before a profile asserts it. The runtime's overlay window stays owned by the anchor in the same process, so the renderer's ownership model is unchanged.

### Interface mapping

| Runtime V1 need | Source | Rules |
| --- | --- | --- |
| Game window | `EnumWindows` + `GetWindowThreadProcessId` against a retained handle of the one game process | Eligible: a visible, unowned top-level window of that process; further criteria are fixed from observation (unverified). Exactly one match, else no binding. A process check alone misses reuse within the same process, so a destroy event, ambiguity or identity loss invalidates the binding and withdraws rendering and input before any rebind. Re-check on every use, because [window handles are reused](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-iswindow). These checks and asynchronous destroy notifications **can still miss** handle reuse within the same process between two checks; unresolved window identity blocks profile qualification for rendering and input. Handing over the process belongs to the bootstrap design |
| Change notification | [`SetWinEventHook`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwineventhook) with `WINEVENT_OUTOFCONTEXT` | A Windows notification hook: the callback runs on Motchi's registering thread with a message pump and runs no code in Minecraft. Foreground changes are observed desktop-wide on the host thread, because a game-only filter misses focus leaving. Callbacks only wake the dispatch thread, which resamples |
| Geometry and DPI | Physical client rectangle from `GetClientRect` and `ClientToScreen`; Motchi process per-monitor aware | Scaling uses the DPI of Motchi's own anchor on that monitor. [`GetDpiForWindow` on the game window](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getdpiforwindow) reflects the game's awareness and is not used |
| Visibility and focus | `IsIconic`, `GetForegroundWindow` | The renderer needs V1 `FOCUSED` even with the ClickGUI closed. Proposal for the steward: `FOCUSED` means the game or the anchor is foreground and the game is not minimized. Input and capture are separately gated on confirmed anchor foreground; losing it sends `CANCEL` and releases capture |
| Framebuffer size | Unknown, 0×0 | Allowed by Runtime V1 rule 4 |
| Frame requests | Host timer on the dispatch thread while render-eligible | Independent of the ClickGUI (OD-09) |
| ClickGUI toggle | [`RegisterHotKey`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerhotkey) | The hotkey is reserved **system-wide** for the whole time the game or Motchi is foreground, and briefly across focus changes. Proposed bindings: `Ctrl+Shift+F8`, fallback `Ctrl+Shift+F9`; failure of either is reported. On `WM_HOTKEY` the dispatch thread re-checks the foreground, activates the anchor, and only after confirmed foreground passes the toggle to the runtime as a V1 key event (the mapping from the hotkey to the runtime's toggle key must be specified in the profile) and follows `capture_intent` / `capture_changed`. If activation is denied the ClickGUI stays closed with no capture. [Windows may deny activation](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setforegroundwindow) when returning focus to the game: the anchor can then stay foreground after the ClickGUI has closed; the host reports it and never forces focus |
| Input while open | Messages of the anchor window, which becomes activatable and hit-testable | The game loses focus and, in single player, may pause (`pauseOnLostFocus`). Delivery through the transparent overlay to the anchor is to be proven by test |
| Input while closed | None; both windows are click-through and no-activate | Motchi takes no input. Windows consumes the registered hotkey itself |
| Capture intent | Applied to Motchi's own window only | The game's capture is never changed by Motchi |
| Rendering | Existing D3D12 and DirectComposition renderer; anchor topmost only while render-eligible | [Topmost orders above non-topmost windows only](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowpos). Visible in normal screen capture |
| Frame samples | Not offered | FPS Display stays hidden, as for absent samples |

The anchor is deliberately unowned by the game window: [cross-process ownership couples the input queues](https://devblogs.microsoft.com/oldnewthing/20130412-00/?p=4683/).

### Input pairing limit (CE-10)

Motchi keeps make and break paired for input it receives, across cancellation. It defers a voluntary focus handoff while a key or button it consumed is still held. After an involuntary focus loss, an orphan release **may** reach whichever window Windows routes it to, including Minecraft, and **this design cannot suppress it**; the same applies to the release of the hotkey's keys. The contract steward must rule whether such direct delivery falls under the CE-10 host rule. If H1 needs an exception, that requires an ADR-003 policy amendment, consumer review and golden fixtures before the profile is approved.

### Work after approval (stages below)

1. `client/host/minecraft/`: anchor window, window discovery, surface publisher, foreground and hotkey handling, session wiring on `host.common` with the S13-B gate.
2. `host.common`: `Session` hardcodes the standalone profile and advertises `FRAME_SAMPLES`. It must pass the approved game profile and capability set through query and create, and omit frame samples. S13 proposes the diff; the S04 owner integrates it unless ownership is explicitly reassigned.
3. Contract steward: a profile ID from `0x1000`, its signed-profile registration, fixtures, consumer review, and amendments to ADR-003 (new host and profile) and ADR-004 (verified executable handoff for this lane).
4. Build policy: module `host.minecraft`, same allowed dependencies as `host.standalone`.

### Further limits

- No game FPS, player or world data, or knowledge of game screens.
- Opening the ClickGUI takes focus from the game; multiplayer keeps running.
- RUN-NEW-2: the game does not see input given to Motchi, so its own inactivity limiter can lower the frame rate while the ClickGUI is open. H1 offers no activity signal, so it does **not** meet the supported activity updates in the S13 scope.
- True exclusive fullscreen gives [no guarantee for a desktop overlay](https://devblogs.microsoft.com/directx/demystifying-full-screen-optimizations/); optional under OD-07 and **NOT_RUN**.
- How anti-cheat services or servers treat an overlay window is outside Motchi's control and untested.

### Qualification before any support claim

Synthetic host tests first: zero, one and many window matches; handle reuse; no window in time; game exit and window destruction during render; focus loss with a held key; denied activation; hotkey conflict; DPI move. Then OD-09 evidence on the real profile: diagnostic rendering with the ClickGUI open and closed, repeated toggles, game screen and fullscreen transitions, resize, minimize and restore, cleanup at shutdown, render and idle overhead; windowed and borderless z-order and click-through in both focus states. Record `pauseOnLostFocus` and `inactivityFpsLimit` per lane. Real-game runs use disposable Prism instances with copied worlds, the S13-D evidence checker and a separate owner approval.

## H2 · in-process adapter

Only if H1's limits are unacceptable. Entry could be a Java agent ([instrumentation](https://docs.oracle.com/en/java/javase/25/docs/api/java.instrument/java/lang/instrument/package-summary.html)) or a native [JVM TI](https://docs.oracle.com/en/java/javase/25/docs/specs/jvmti.html) agent loaded at startup. Both need a trusted file that already exists, neither supplies a Minecraft callback interface, and neither is an OD-01-compliant first entry. It also needs: listed approval of each transformed game method (render frame, close, input and screen handling); an ADR-004 amendment binding verified bytes to the in-process load; a game profile asserting the four required host capabilities and whichever of the four optional ones it implements; no dynamic attach. [Java 25 permits restricted native loading with a warning by default](https://docs.oracle.com/en/java/javase/25/docs/specs/man/java.html); the real launcher policy and exact-byte loading remain to be verified.

## What approval would and would not do

Approval comes in two stages. **Stage 1** (decision D1): the profile work (contracts, fixtures, ADR amendments, proposed diffs) and a synthetic prototype under `tests/`. **Stage 2**: `client/host/minecraft/` and its policy entry begin only after the owner approves the game profile and an independent review accepts it. Neither stage approves a real-game run, a bootstrap mechanism, Beta or Stable release, or any claim of OD-07 support. S13 acceptance, Q14, Q15 and canonical G2/G4 stay **BLOCKED**.

## Decisions requested

OD-01 and [AGENTS](../../../AGENTS.md) permit temporary processes and forbid permanently running background services. H1's host lives as long as the game, which is longer than the loader.

| # | Decision | Recommendation |
| --- | --- | --- |
| D1 | Host model: H1, H2, H3 or none for now | H1 |
| D2 | Permit a Motchi host process that lives as long as the game, separate from the loader that exits after readiness. Residual: after a stop timeout the quarantined host process can stay alive **after Minecraft has exited** | Yes, if D1 is H1 |
| D3 | For **synthetic work only**, accept the reduced scope: hidden FPS Display; focus loss while the ClickGUI is open; possible return-to-game focus denial; no activity updates and possible frame-rate limiting; no exclusive-fullscreen guarantee; `Ctrl+Shift+F8` / `F9` reserved system-wide the whole time the game or Motchi is foreground and briefly across focus changes | Yes |
| D4 | Accept the CE-10 residual limit above, subject to the steward's ruling and, if needed, the ADR-003 amendment | Yes, if D1 is H1 |

Not asked now: amending S13's supported-activity requirement. S13 acceptance stays **BLOCKED** until it is met or formally changed.

Rollback of an approved H1 implementation: remove the module and its policy entry; the profile ID stays reserved.
