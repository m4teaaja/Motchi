# Minecraft H2 interface specification (draft for independent review)

**Date** · 2026-12-05. **Status** · DRAFT, not reviewed, not approved. The owner chose H2, an in-process adapter, as the preferred target for specification and review ([owner decisions](../../OWNER_DECISIONS.md)). This document implements nothing and approves no hook, game profile, bootstrap mechanism or real-game run. OD-01 is unchanged: how trusted bytes first enter the process is **not** solved here.

**Target** · Minecraft Java 26.3, Java 25, Windows x64, one game process. Research evidence exists for one profile only ([findings](../../research/NATIVE_GAME_INTEGRATION_FINDINGS.md)); it is not product evidence.

## Binding requirements

| Source | Requirement |
| --- | --- |
| D2 | No Motchi process intentionally keeps running after Minecraft has ended. |
| D4 | A key or button that Motchi consumed never reaches the game, neither as press, repeat, release nor as polled state. A design that cannot guarantee this for a path does not pass. |
| Runtime V1 | Non-reentrant dispatch on one host thread; stop before window destruction; never unload while active; the runtime never alters the host window. |
| AGENTS | No dynamic attach, no remote execution, no concealment, no capture suppression, no unapproved game hooks. |

## Components

1. **Entry (blocked on OD-01).** A start-time JVM agent (`-javaagent` or `-agentpath`). Dynamic attach is excluded. The bytes loaded must be the verified bytes (ADR-004 amendment needed). How the first file becomes trusted stays open.
2. **Java adapter.** Contains only the listed transformations. It converts game facts into calls on the native bridge and holds no policy.
3. **Native host.** `host.common` (`Session`, input pairing, the S13-B gate) plus the runtime. It owns the overlay window, device and threads.

No second long-lived process. Any loader or provisioning helper has exited before the game loop starts, or is bound to the game's lifetime by a kill-on-close job. After a stop timeout the runtime stays loaded and quarantined **inside the game process**; process exit ends it.

## Interface points

Each row is a separate approval item. No game class or method name is approved until it is listed per exact game version with its transformation, its failure behaviour and a reviewer's sign-off.

| # | Fact or action | Runtime V1 use | Candidate mechanism | Must be proven before approval |
| --- | --- | --- | --- | --- |
| I1 | Window identity, client size, DPI, focus, minimize | `create` surface handle, `surface_changed` | SDL3 window properties for the `HWND` (documented SDL API) plus documented Win32 queries | The game's SDL3 module and window are identified without scanning other processes; handle changes on fullscreen switches |
| I2 | One tick per rendered frame on the dispatch thread | `request_frame`, `pump` | One transformation of a frame method | Which thread it is; behaviour during nested frames (world open, save, disconnect re-enter rendering); exceptions never escape into the game |
| I3 | Keyboard, text, mouse, wheel | `input` and its dispositions | SDL3 events before the game handles them: either an event filter that preserves any existing filter, or a transformation of the game's event handlers | **Every** path by which the game reads input: events, polled key and mouse state, relative mouse motion, IME text. Suppression on each path (D4) |
| I4 | Cursor and capture | `capture_intent`, `capture_changed` | SDL3 cursor and relative-mouse calls, applied on the owning thread | The prior state is restored on every exit, including focus loss, stop and quarantine; the game does not fight the change |
| I5 | Game shutdown and window destruction | `request_stop`, `poll_stop`, `destroy` | One transformation of the game's close method; a JVM shutdown hook only as a backstop | Stop completes before the window is destroyed, within 5,000 ms; the game still closes when stop fails |
| I6 | Game frame time and counter | `frame_sample`, FPS Display | Sampled at the I2 point; a sample describes the previous frame | Source of the counter; absent or stale samples hide FPS |
| I7 | Activity while the ClickGUI consumes input | none in Runtime V1 | **Not proposed.** Resetting the game's inactivity limiter changes game behaviour and needs its own decision | Whether frame limiting while the ClickGUI is open is acceptable |
| I8 | Diagnostics | `diagnostic` | Bounded local sink | No credentials, tokens, user paths or option values |

## Dispatch and lifetime rules

- All Runtime V1 dispatch calls come from the single thread identified for I2. Facts observed on another thread are queued with a bound and delivered there.
- Nested frame or surface events are dropped or deferred by the S13-B gate and never forwarded. No blocking game operation is called from any Motchi callback.
- A failure in Motchi disables Motchi and returns input and cursor to the game. It never terminates the game or a game thread.
- Native images are never unloaded while the process runs, unless Runtime V1 `motchi_rt_unload_permitted` holds; the default is to keep them loaded.

## Profile and capabilities

A game profile ID from `0x1000` with ADR-003 amendment, steward change, consumer review and golden fixtures. Required: `SURFACE_EVENTS`, `NON_REENTRANT_EVENTS`, `STOP_BEFORE_SURFACE_DESTROY`, `NO_UNLOAD_WHILE_ACTIVE`; each is an assertion that needs its own evidence (I1, I2, I5, lifetime rules). Offered only after proof: `INPUT_EVENTS` (I3), `CAPTURE_CONTROL` (I4), `FRAME_SAMPLES` (I6), `DIAGNOSTIC_SINK` (I8). `Session` today hardcodes the standalone profile and must take the approved profile and capability set.

## D4 acceptance cases

For each input path found under I3: press consumed then release; key repeat; focus lost while held, release elsewhere, focus regained; ClickGUI closed while held; overflow and `CANCEL`; nested frames while held; stop and quarantine while held; modifier and mouse-button combinations. Pass means the game observes none of the consumed input on any path. Polled state that still reports a consumed key as down is a failure.

## Stages

1. Independent review of this specification.
2. Synthetic harness under `tests/` with a fake game loop covering the dispatch, lifetime and D4 cases. No Minecraft, no agent.
3. Version-exact list of game methods and transformations for I2, I3 and I5, each independently reviewed and approved by the owner.
4. Real-game runs only on disposable Prism instances with copied worlds, after a separate owner approval.

S13 acceptance, Q14, Q15 and canonical G2/G4 stay **BLOCKED**.

## Open questions and risks

- OD-01 first entry and verified in-process loading (ADR-004).
- Whether the game polls input state, which would make an event filter alone insufficient for D4.
- Dispatch thread identity in 26.3 and with other mods or launchers present.
- Mojang does not support modifying Java Edition; interfaces may change with every version. Treatment by anti-cheat services and servers is untested.
- Java 25 warns about, and may restrict, native access; real launcher JVM flags are unverified.
