# Minecraft H2 interface specification (draft for independent review)

**Date** · 2026-12-05. **Status** · DRAFT, not approved. Independent review signed it off as fit for owner presentation (after two REWORK rounds, `63c3819`); that approves nothing. The owner chose H2, an in-process adapter, as the preferred target for specification and review ([owner decisions](../../OWNER_DECISIONS.md)). This document implements nothing and approves no hook, game profile, bootstrap mechanism or real-game run. OD-01 is unchanged: how trusted bytes first enter the process is **not** solved here.

**Target** · Minecraft Java 26.3, Java 25, Windows x64, one game process. Research evidence exists for one profile only ([findings](../../research/NATIVE_GAME_INTEGRATION_FINDINGS.md)); it is not product evidence.

## Binding requirements

| Source | Requirement |
| --- | --- |
| D2 | No Motchi process intentionally keeps running after Minecraft has ended. |
| D4 | A key or button that Motchi consumed never reaches the game as press, repeat, release or polled state. A design that cannot guarantee this for a path does not pass. |
| OD-01 | One JVM argument, normal launcher start, no permanent installation, no extra end-user setup; the temporary loader exits. |
| Runtime V1 | Non-reentrant dispatch on one host thread; `query` before allocation; stop and observed quiescence before window destruction; never unload while active; the runtime never alters the host window. |
| AGENTS | No dynamic attach, no remote execution, no concealment, no capture suppression, no unapproved game hooks. |

## Components and ownership

1. **Entry (blocked on OD-01).** `-javaagent` and `-agentpath` are **unqualified candidates**, not choices. Approval needs proof of the complete flow: trusted first execution from the one argument, a fresh authorized TUF download, the verified file identity held through load, restricted dependency search and fail-closed rejection (ADR-004 amendment). Dynamic attach is excluded.
2. **Host (host side of Runtime V1).** The Java adapter (only the listed transformations, no policy), the native bridge and `host.common` (`Session`, input pairing, the S13-B gate).
3. **Runtime.** Owns the overlay window, D3D device, composition and its threads. The host passes no graphics state.

**Process lifetime (D2, OD-01).** The loader or provisioning helper exits after initialization, as OD-01 requires; a kill-on-close job is only a backstop and proves neither requirement. To be tested: zero surviving Motchi processes after normal game exit, startup failure and abrupt game death.

## Initialization

In order: match the signed profile and compatibility target; `query` before any allocation; `create`; `initialize`, which returns `PENDING`; readiness is reported once, asynchronously, for that instance generation; callbacks for an older generation are rejected. To be tested: unsupported profile, failed initialization, stop during initialization, late readiness.

## Interface points

Each row is a separate approval item. No game class or method is approved until it is listed per exact game version with its transformation, failure behaviour and a reviewer's sign-off.

| # | Fact or action | Runtime V1 use | Candidate mechanism | Approval criteria (each needs a test) |
| --- | --- | --- | --- | --- |
| I1 | Window identity, client size, DPI, focus, minimize | `create` surface handle, `surface_changed` | SDL3 window properties for the `HWND` plus documented Win32 queries | `HWND` lookup was shown on one research profile only; handle replacement is unverified. V1 rejects a changed `HWND` on the same instance, so: prove the handle stays stable across fullscreen switches, or stop and quiesce and create a new instance. Surface generations strictly increase; focus, minimize and DPI changes; borderless client and framebuffer differing within the V1 tolerance |
| I2 | One tick per rendered frame on the dispatch thread | `request_frame`; `pump` is host-local | One transformation of a frame method | Thread identity and cadence during nested frames (world open, save, disconnect), pause, minimize and shutdown. A dropped or overflowing callback never loses a required surface, capture or stop transition. Exceptions never escape into the game |
| I3 | Keyboard, text, mouse, wheel | `input`, dispositions `PASS`, `CONSUMED`, `DROPPED` | SDL3 events before the game handles them, by a filter that preserves any existing filter, or a transformation of the game's handlers | See "Input and D4" |
| I4 | Cursor and capture | `capture_intent`, `capture_changed` | SDL3 cursor and relative-mouse calls | Intent, then action on the input-owner thread, then acknowledgement with a strictly increasing epoch. Denial; exact restoration of cursor and capture after focus loss, GUI close, fault, stop and quarantine, with held-input pairing preserved. The game does not fight the change |
| I5 | Game shutdown and window destruction | `request_stop`, `poll_stop`, `destroy` | Transformations covering **every** window-destruction path; a JVM shutdown hook only as a backstop | Quiescence observed and GPU work retired before the window is destroyed. See "Stop timeout" |
| I6 | Game frame time and counter | `frame_sample`, FPS Display | Sampled at the I2 point; describes the previous frame | A real per-instance frame counter that only increases, valid timing, and FPS hidden when samples are absent or stale |
| I7 | Activity while the ClickGUI consumes input | none in Runtime V1 | **Not proposed**: resetting the game's inactivity limiter changes game behaviour | Needs an explicit owner disposition. Acceptance test for frame limiting and focus behaviour with the ClickGUI open |
| I8 | Diagnostics | `diagnostic` from runtime threads | Bounded local sink | Non-blocking under saturation; no credentials, tokens, user paths or option values |
| I9 | Overlay coexistence | none | Runtime-owned window | Closing the ClickGUI leaves the diagnostic overlay working; normal capture still shows it; an external close can neither destroy it while rendering nor select it as the process main window |

## Input and D4

**Inventory first.** A version-exact list of every path by which the game learns about input: events, polled key and mouse state, cached key bindings, raw and relative mouse motion, wheel, text and IME. An event filter alone proves nothing about state reads; a path without a suppression mechanism blocks approval.

**Dispositions.** `PASS`: the game receives the event unchanged, exactly once. `CONSUMED`: the game receives nothing on any path. `DROPPED`: the host also withholds it. **The routing chosen for a press holds until its release**, also across an `input` error, a disabled Motchi and quarantine: for a withheld press, repeats, release and polled state stay withheld; for a passed press, repeats, release and polled state stay passed. Only presses that begin after a fault or disable pass to the game.

**Acceptance trace.** For each path: zero observations of consumed input, **and** exactly-once delivery of passed input with no key left stuck in game-owned state. Cases: consume then release; repeat; focus lost while held, released elsewhere, focus regained; ClickGUI closed while held; game screen change or policy change while held; overflow and `CANCEL`; nested frames while held; faults; stop and quarantine while held; modifier and mouse-button combinations.

## Stop timeout

A 5,000 ms timeout means `QUARANTINED`, **not** stopped. The host may then not claim stop-before-surface-destroy, may not free or unload anything and may not start a competing instance. Whether the game is allowed to proceed with window destruction in that state conflicts with the binding rule and must be **decided by the contract steward** before I5 can be approved. This document does not decide it.

## Dispatch and lifetime rules

- All dispatch calls come from the single thread identified for I2. Facts from other threads are queued with a bound and delivered there.
- Nested events are never forwarded **while nested**. The S13-B gate drops nested frames. It keeps the newest valid surface fact and delivers it once the host is idle, and cancels interaction at once if a nested fact shows lost focus, visibility or a minimized window, so no required surface transition is lost. No blocking game operation is called from a Motchi callback.
- A failure in Motchi disables Motchi and restores input and cursor. It never terminates the game or a game thread.
- Native images are not unloaded while the process runs unless `motchi_rt_unload_permitted` holds; the default is to keep them loaded.

## Profile and capabilities

A game profile ID from `0x1000` with ADR-003 amendment, steward change, consumer review and golden fixtures. Required: `SURFACE_EVENTS`, `NON_REENTRANT_EVENTS`, `STOP_BEFORE_SURFACE_DESTROY`, `NO_UNLOAD_WHILE_ACTIVE`; each is an assertion with its own evidence (I1, I2, I5, lifetime rules). Offered only after proof: `INPUT_EVENTS` (I3), `CAPTURE_CONTROL` (I4), `FRAME_SAMPLES` (I6), `DIAGNOSTIC_SINK` (I8). `Session` today hardcodes the standalone profile and must take the approved profile and capability set.

## Stages and gates

1. Independent review of this specification.
2. Synthetic harness under `tests/` with a fake game loop covering initialization, dispatch, lifetime and the D4 trace. No Minecraft, no agent.
3. Version-exact lists for I1 to I5 and I9, each independently reviewed and approved by the owner.
4. Real-game runs only after independent review of the exact profile, every concrete game interface **and the complete OD-01 flow**, plus a separate owner approval; disposable Prism instances with copied worlds only.

S13 acceptance, Q14, Q15 and canonical G2/G4 stay **BLOCKED**.

## Open questions and risks

- OD-01 first entry and verified in-process loading (ADR-004).
- Whether the game polls input state or caches bindings.
- Dispatch thread identity in 26.3 and with other mods or launchers present.
- Window destruction while quarantined (steward decision).
- Mojang does not support modifying Java Edition; interfaces may change with every version. Treatment by anti-cheat services and servers is untested.
- Java 25 warns about, and may restrict, native access; real launcher JVM flags are unverified.
