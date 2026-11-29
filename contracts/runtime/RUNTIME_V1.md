# Runtime V1 contract

**Version** · ABI 1.0, frozen by S00 on 2026-11-29 for the owned standalone development lane. **Steward** · S00. **Header** · [`include/motchi/runtime_v1.h`](include/motchi/runtime_v1.h). **Reference helpers** · [`include/motchi/runtime_v1_reference.h`](include/motchi/runtime_v1_reference.h). **Golden fixtures** · [`fixtures/layout-v1.0.txt`](fixtures/layout-v1.0.txt), [`fixtures/status-v1.0.txt`](fixtures/status-v1.0.txt). **Sources** · [architecture Runtime V1](../../docs/architecture/ARCHITECTURE.md#runtime-v1), [ADR-003](../../docs/architecture/decisions/ADR-003-runtime.md) and its 2026-11-29 amendment, [02G findings](../../docs/research/NATIVE_GAME_INTEGRATION_FINDINGS.md).

This document is normative. The header is its binding. If the two disagree, the contract tests fail and the steward resolves the conflict through an ADR amendment. Nothing here approves a game host, an entry point or a dynamically loaded product module.

## Scope and principles

- Runtime V1 connects one host to one native runtime image. In the foundation the only host is the Motchi-owned standalone executable, which links the runtime statically and calls the table directly.
- Plain C11 types only. Fixed-width integers, IEEE `float`, data pointers and function pointers. No C++ types, exceptions, STL, JVM, OS or service objects. 64-bit targets only. The reviewed target is Windows x64 (`MOTCHI_RT_CALL` is `__cdecl`, the single x64 convention). The same layout holds on LP64 Linux, which CI uses only to prove the header is portable C/C++.
- Every table and data structure starts with `struct_size`. Every reserved field is zero. Bits not defined for the negotiated minor are zero.
- Extension is append-only within major 1. A new minor may append fields to the end of a structure and define new capability or flag bits. It never moves, resizes, renumbers or reinterprets anything already defined. A new major requires explicit signed compatibility and independent approval.
- Each allocation is freed by its origin. The runtime allocates and frees instances. The host allocates and frees every structure it passes. Spans and arrays are borrowed for the duration of one call and copied if retained.

## Layout

Golden offsets and sizes are recorded in [`fixtures/layout-v1.0.txt`](fixtures/layout-v1.0.txt). C and C++ builds of [`tests/contract/runtime/`](../../tests/contract/runtime/) print the actual layout and must match it byte for byte. The header also carries `static_assert` checks of every V1.0 size.

| Structure | V1.0 size | Direction and ownership |
| --- | --- | --- |
| `motchi_rt_utf8` | 16 | Borrowed UTF-8 span. Not NUL-terminated. `data` may be NULL only when `size` is 0. U+0000, overlong forms, surrogates and values above U+10FFFF are invalid. |
| `motchi_rt_table_header` | 32 | Leading header of `motchi_rt_host_v1` and `motchi_rt_api_v1`. |
| `motchi_rt_host_v1` | 72 | Host-owned callback table. Must stay valid and unchanged from `create` until `destroy` returns. |
| `motchi_rt_api_v1` | 120 | Runtime-owned immutable function table returned by `motchi_runtime_v1_get_api`. |
| `motchi_rt_query_info` / `motchi_rt_query_result` | 24 / 32 | Host-owned input and sized output. |
| `motchi_rt_create_info` | 64 | Host-owned. Spans copied by the runtime before `create` returns. |
| `motchi_rt_init_info` | 16 | Host-owned. |
| `motchi_rt_surface_info` | 48 | Host-owned. Carries no screen position. |
| `motchi_rt_input_event` / `motchi_rt_input_batch` | 32 / 32 | Host-owned events. Host-owned disposition buffer written by the runtime. |
| `motchi_rt_capture_info` | 16 | Host-owned. |
| `motchi_rt_frame_sample` | 32 | Host-owned. |
| `motchi_rt_stop_status` | 24 | Host-owned sized output. |
| `motchi_rt_diagnostic` | 40 | Runtime-owned, borrowed by the host callback for the duration of the call. |

**Sized outputs.** For `motchi_rt_query_result` and `motchi_rt_stop_status` the caller sets `struct_size` to its buffer capacity. The callee writes at most the V1.0 prefix it knows, sets `struct_size` to the number of bytes written and never touches bytes beyond them. Capacity below the V1.0 size returns `MOTCHI_RT_E_BUFFER_TOO_SMALL` and writes nothing.

**Sized inputs.** A receiver accepts `struct_size` between the V1.0 size and `MOTCHI_RT_MAX_STRUCT_SIZE` (4,096). It reads only the prefix it knows. A larger size from a newer peer is accepted and the extra bytes are ignored. A smaller size is `MOTCHI_RT_E_STRUCT_SIZE`.

## Status codes

`motchi_rt_status` is `int32_t`. Values are fixed and never renumbered. The category is `status / 100`. The complete table is pinned in [`fixtures/status-v1.0.txt`](fixtures/status-v1.0.txt).

| Category | Range | Meaning and caller action |
| --- | --- | --- |
| Success | 0–99 | `OK` 0, `PENDING` 1 (completion reported later), `DROPPED` 2 (accepted, intentionally discarded input, including stale or duplicate frame samples). |
| Negotiation | 100–199 | Rejected before any instance resource exists: `ABI_MAJOR_UNSUPPORTED`, `STRUCT_SIZE`, `RESERVED_NONZERO`, `MISSING_CAPABILITY`, `PROFILE_UNSUPPORTED`, `PLATFORM_UNSUPPORTED`. Do not retry with the same inputs. |
| Argument | 200–299 | `NULL_ARGUMENT`, `INVALID_ARGUMENT`, `BUFFER_TOO_SMALL`, `INVALID_UTF8`, `SPAN_TOO_LONG`, `SURFACE_MISMATCH`, `SURFACE_SIZE_INCONSISTENT`. The call had no effect. |
| State | 300–399 | `WRONG_STATE`, `REENTRANT` (nested event refused and dropped), `STALE_GENERATION` (event dropped), `STOPPING` (admission closed), `QUIESCENCE_TIMEOUT` (stop incomplete, instance quarantined). |
| Resource | 400–499 | `OUT_OF_MEMORY`, `DEVICE_UNAVAILABLE`, `QUEUE_FULL`, `DEADLINE_EXCEEDED`, `BUSY` (a previous instance is still stopping or quarantined), `IO`. |
| Internal | 500–599 | `INTERNAL`. The runtime disables itself and the host returns to safe input. |

Unknown status values received from a newer peer are treated by category, and an unknown category is treated as `INTERNAL`.

## Identifiers

| Identifier | V1.0 values | Rule |
| --- | --- | --- |
| Profile | `MOTCHI_RT_PROFILE_STANDALONE_DEV` = 1 | 0 is invalid. Every other value is `PROFILE_UNSUPPORTED`. No game host profile exists. Values from `0x1000` are reserved for profiles approved under OD-01 by ADR amendment. |
| Platform | `MOTCHI_RT_PLATFORM_WINDOWS_X64` = 1 | Every other value is `PLATFORM_UNSUPPORTED`. |
| Lifecycle state | `NEW` 1, `INITIALIZING` 2, `READY` 3, `ACTIVE` 4, `STOPPING` 5, `STOPPED` 6, `FAILED` 7, `QUARANTINED` 8 | Reported by `poll_stop`. |

## Capabilities and negotiation

| Host bit | Name | Meaning |
| --- | --- | --- |
| 0 | `SURFACE_EVENTS` | Host publishes surface identity, size, DPI and focus. **Required.** |
| 1 | `INPUT_EVENTS` | Host delivers input batches. |
| 2 | `CAPTURE_CONTROL` | Host applies capture intents and acknowledges them through `capture_changed`. Requires `capture_intent`. |
| 3 | `FRAME_SAMPLES` | Host supplies an approved host frame counter or interval. |
| 4 | `DIAGNOSTIC_SINK` | Host accepts structured diagnostics. Requires `diagnostic`. |
| 5 | `NON_REENTRANT_EVENTS` | Host asserts frame and surface events are delivered non-reentrantly. **Required.** |
| 6 | `STOP_BEFORE_SURFACE_DESTROY` | Host asserts it stops the runtime before destroying the target window. **Required.** |
| 7 | `NO_UNLOAD_WHILE_ACTIVE` | Host asserts it never unloads a runtime image while its threads, callbacks or GPU work can run, and keeps it loaded after a quiescence timeout. **Required.** |

| Runtime bit | Name | Meaning |
| --- | --- | --- |
| 0 | `OWNS_RENDERER` | Runtime owns the D3D device, composition, swap chain and pacing. The host passes no GL, Vulkan or D3D state. |
| 1 | `INPUT` | Runtime consumes input batches. |
| 2 | `FRAME_SAMPLES` | Runtime consumes host frame samples (FPS Display). |
| 3 | `CAPTURE_INTENT` | Runtime may ask the host to acquire or release capture. |

Negotiation is side-effect free and happens in `query` before any allocation. `motchi_rt_negotiate_headers` and `motchi_rt_negotiate_v1` implement it. Checks run in this order, and the first failure is returned:

1. Null table → `NULL_ARGUMENT`.
2. Each table's `struct_size` must be at least its V1.0 size and at most 4,096 → `STRUCT_SIZE`. `reserved0` must be zero → `RESERVED_NONZERO`. `abi_major` must be 1 → `ABI_MAJOR_UNSUPPORTED`.
3. The negotiated minor is `min(host.abi_minor, runtime.abi_minor)`. Each side reads only fields defined at that minor that also lie inside the peer's `struct_size`.
4. Offered bits unknown at the negotiated minor are masked off. Unknown optional bits never fail negotiation.
5. The runtime requirement is `runtime.required_capabilities | MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0`. The binding lifecycle bits cannot be waived by a runtime table. Any required bit absent from the masked host offer, including a required bit that is unknown at the negotiated minor, is `MISSING_CAPABILITY`. The same rule applies to `host.required_capabilities` against the masked runtime offer.
6. Callback presence: `readiness` is always required. `diagnostic` is required with `DIAGNOSTIC_SINK`, `capture_intent` with `CAPTURE_CONTROL`. A missing pointer is `NULL_ARGUMENT`.
7. `query_info` and `create_info` carry the profile and platform. Unsupported values fail before allocation.

The loader checks signed target compatibility (see [compatibility contract](../compatibility/README.md)) before startup. The executable negotiates against its actual host before allocation. Mixed-version behavior is pinned by the offered-minor matrix in the contract tests.

## Operations

| Operation | Thread | Behavior |
| --- | --- | --- |
| `motchi_runtime_v1_get_api(major)` | Any | Returns the immutable table for major 1, otherwise NULL. Side-effect free. |
| `query(info, result)` | Any, thread-safe | Validates `info`, negotiates and writes the sized result. No allocation and no global state change. |
| `create(info, out)` | Host dispatch thread | Validates and negotiates again, copies spans and creates an inactive instance (`NEW`). `*out` is written only on `OK`. `BUSY` while a previous instance from the same image is stopping or quarantined. Partial creation frees what it made. |
| `initialize(instance, info)` | Dispatch | `NEW` only, else `WRONG_STATE`. Starts internal resources for `instance_generation` and returns `PENDING`, or a failure after cleaning up. Readiness is reported exactly once through `readiness(context, generation, status)`, never synchronously from inside `initialize`. If not ready within `readiness_timeout_ms` the runtime reports `DEADLINE_EXCEEDED`, enters `FAILED` and requires `request_stop`. |
| `surface_changed(instance, info)` | Dispatch | Validates with `motchi_rt_validate_surface`. Order: size, flags, identity (`SURFACE_MISMATCH` unless the handle equals the approved `create_info.surface_handle`), generation (must strictly increase, else `STALE_GENERATION` and dropped), extents. |
| `request_frame(instance, generation)` | Dispatch | Invalidates at most one render slot. A request merged into the pending slot returns `MOTCHI_RT_OK`. Generation other than the current surface generation returns `STALE_GENERATION` and is dropped. Never blocks on the GPU. |
| `input(instance, batch)` | Dispatch | Validates the whole batch first; on failure nothing is processed. `disposition_capacity < event_count` is `BUFFER_TOO_SMALL`. Writes one disposition per event without blocking dispatch: `PASS`, `CONSUMED` or `DROPPED` (stale capture epoch, overflow, stopping). |
| `capture_changed(instance, info)` | Dispatch | Host-authoritative capture state. Epoch must strictly increase, else `STALE_GENERATION`. |
| `frame_sample(instance, sample)` | Dispatch | Optional host game timing. A sample whose `frame_index` does not increase returns `DROPPED`. Absent or stale samples hide FPS. Overlay refresh is never substituted for game FPS. Standalone samples carry `SAMPLE_SYNTHETIC`. |
| `request_stop(instance, reason)` | Any, thread-safe | Atomically invalidates the generation and closes admission. Later event calls return `STOPPING`. Returns `OK` the first time and the same terminal result on every repeat. |
| `poll_stop(instance, status)` | Dispatch | `PENDING` while stopping, `OK` once quiescent (`STOPPED`), `QUIESCENCE_TIMEOUT` once the stop exceeds `MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS` (5,000 ms) without quiescence (`QUARANTINED`). A quarantined instance may later report `OK` if its work drains. |
| `destroy(instance)` | Dispatch | Valid only in `STOPPED`, else `WRONG_STATE` and nothing is freed. Called exactly once by the owner. The handle is invalid afterwards. |

Stop sequence inside the runtime: close admission, revoke capture on its owning thread, wake workers, drain accepted callbacks, flush bounded persistence, retire GPU work with a confirmed fence, destroy the runtime's own window, join threads, then acknowledge quiescence. No callback is invoked after `destroy` returns.

## Binding lifecycle rules

These rules come from the ADR-003 amendment and the 02G findings. They are binding on every host and runtime, and the three host assertion bits make them part of negotiation.

1. **Non-reentrant host events.** A host delivers frame and surface events non-reentrantly. If a blocking host operation renders nested frames (Minecraft 26.3 world open, save and disconnect do), the host drops or defers the nested events and never forwards them. A runtime that nevertheless observes a nested event call on the dispatch thread returns `MOTCHI_RT_E_REENTRANT` and drops it (`motchi_rt_dispatch_enter`). No runtime callback invokes a blocking host operation, and no host callback calls back into the runtime.
2. **Stop before window destruction.** A host calls `request_stop` (reason `SURFACE_CLOSING`) and observes quiescence through `poll_stop` before it destroys the target window.
3. **No unload while active.** A host must not unload a native runtime image while any thread it started, callback it registered or GPU work it owns can still run. Unload is permitted only after `poll_stop` reported quiescence, `destroy` returned and no instance remains quarantined (`motchi_rt_unload_permitted`). If quiescence times out, the image stays loaded and the instance quarantined. A timeout never results in an unload. One stuck instance prevents a competing instance (`BUSY`).
4. **Framebuffer tolerance.** The runtime maps coordinates from the host-published physical client size of the current generation. Within one generation it accepts a framebuffer that differs from the client area by at most `MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX` (2) per axis, such as 26.3's 1,921-pixel borderless window over a 1,920-pixel framebuffer. A larger difference is `SURFACE_SIZE_INCONSISTENT`. Framebuffer 0×0 means unknown.

## Thread affinity

| Function or callback | Caller thread | Constraints |
| --- | --- | --- |
| `get_api`, `query` | Any | Thread-safe, no side effects. |
| `create`, `initialize`, `surface_changed`, `request_frame`, `input`, `capture_changed`, `frame_sample`, `poll_stop`, `destroy` | The instance's single host dispatch thread | Serialized and non-reentrant. Bounded, never blocking on rendering, network or disk. |
| `request_stop` | Any host thread | Thread-safe and idempotent. |
| `readiness` | Any runtime thread | Exactly once per instance generation. Schedules host work only. |
| `diagnostic` | Any runtime thread | Bounded, non-blocking. Context is sanitized: no credentials, tokens, absolute user paths or option values. |
| `capture_intent` | Runtime UI thread | Host applies the decision on its input owner thread and acknowledges with `capture_changed`. |
| `stop_progress` | Any runtime thread | Optional wake-up hint to call `poll_stop`. |

## Data rules

- `create_info.data_root` is the Motchi-owned absolute data directory (UTF-8, at most 1,024 bytes). A runtime may enforce a stricter documented limit and return `MOTCHI_RT_E_INVALID_ARGUMENT`. Standalone `ScopedRoot` accepts drive-letter absolute paths up to 160 characters. The standalone host must supply a conforming root. Long-path support is deferred. `options` holds local `key=value` lines (at most 4,096 bytes). Neither carries a service origin, credentials, trust state or test hooks.
- `surface_handle` is the host-approved target surface. On `windows-x64` it is the value of the target top-level `HWND`. The runtime uses it to attach its own composition surface and may query the client rectangle's screen origin and monitor read-only. These are the only permitted queries against the host window. The runtime must never alter the host window.
- Client extents are 1–16,384 physical pixels. Minimized surfaces carry `SURFACE_MINIMIZED` and 0×0. DPI is 48–960 per axis. On `windows-x64`, `dpi_x` is authoritative and `dpi_y` is informational.
- Input: `KEY` uses the set-1 scan code (`0xE0` prefix in bits 8–15 for extended keys) with value 0 up, 1 down, 2 repeat. `TEXT` carries a Unicode scalar value and is distinct from key events. Pointer coordinates are normalized to the client area in [0, 1]. `WHEEL` carries valid normalized `x`, `y` and a delta in 1/120 notches. The UI uses the wheel position when present and falls back to the last pointer position. For `MOUSE_BUTTON`, the host maps platform buttons to `code` 1 left, 2 right, 3 middle, 4 and 5 extra buttons. At most 256 events per batch.
- `CANCEL` discards transient interaction after overflow or focus loss. The runtime must consume the matching break for a make it consumed, including after `CANCEL` or capture loss. The host must suppress any orphan break for a consumed make from pass-through delivery. ClickGUI retains a bounded consumed-make ledger across `CANCEL` and close.
- Frame samples: at least one of `HAS_TIMESTAMP` and `HAS_INTERVAL`. Intervals are 1 ns to 10 s. The first `frame_index` must be 1 or higher. The host frame counter is per instance and must not reset on a new surface generation. The runtime must reject samples marked `MOTCHI_RT_SAMPLE_SYNTHETIC` unless the profile is `MOTCHI_RT_PROFILE_STANDALONE_DEV`.

## Change control

A change to this contract requires the steward, review by every consumer (S01–S04 and later host owners), updated golden fixtures and an ADR-003 amendment for policy or ABI changes. Minor additions follow the append-only rule and update both fixtures. The contract tests, `tests/contract/runtime/`, must pass on Windows MSVC (C11 and C++20) and Linux gcc/clang.

### Errata 1.0.1 (wording only)

The ABI remains 1.0. The observable rules are recorded in [`fixtures/errata-v1.0.1.txt`](fixtures/errata-v1.0.1.txt).

- CE-01 · Documented standalone data-root limit.
- CE-02 · First frame index is at least 1.
- CE-03 · Frame counter is per instance across surface generations.
- CE-04 · Synthetic samples are standalone-only.
- CE-05 · Read-only client origin and monitor queries on the approved surface.
- CE-06 · `dpi_x` is authoritative on Windows x64.
- CE-07 · Coalesced frame requests return `MOTCHI_RT_OK`.
- CE-08 · Normalized wheel position and UI fallback.
- CE-09 · Host mapping of mouse button ordinals.
- CE-10 · Consumed make/break pairing across cancellation and capture loss.
