# ADR-003 · One host-owned C runtime contract

**Status** · Recommended. S00 owns the specification and the compatibility fixtures.

Use fixed-width, sized C tables and opaque handles with negotiated ABI major/minor and explicit host capabilities. Keep the strong lifetime and ownership split from Motchi's table and the host-owned lifecycle from `DemoRuntime`. Replace the JavaVM and update callbacks with scoped local host facts, input, readiness and structured errors. The native renderer owns frames. Use explicit borrowed/copied data and free-by-owner rules, typed cancellation and quiescence. The initial contract is exercised in a single native executable. Separate startup IPC never crosses the frame path.

Reusing the native ABI as written would bring JVMTI assumptions, updater/health coupling and no explicit frame/input contract. Using Java `DemoRuntime` as the product contract would place rendering and widget lifecycle behind a runtime bridge and double ownership. Runtime-only diagnostics and fault handling remain host-specific at the edge. Verify both language layouts, version skew, stop-vs-init and no callback after destroy. [Operations and threading](../ARCHITECTURE.md#runtime-v1)

**Amendment · 2026-11-29 (lifecycle requirements from research evidence).** These two rules are binding on Runtime V1 and on any host that loads a native runtime module. The S00 steward codifies them with golden fixtures.

1. **No unload while active.** A host must not unload (`FreeLibrary`) a native module while any thread the module started, any callback it registered or any GPU work it owns can still run. Unload is permitted only after `request_stop`/`poll_stop` report quiescence, all runtime threads have been joined, all callbacks have been deregistered and `destroy` has returned. If quiescence times out, the module stays loaded and quarantined and the stop remains incomplete. A timeout never results in an unload.
2. **Non-reentrant host events.** Frame and surface events are delivered non-reentrantly. A host whose blocking operations render nested frames (Minecraft 26.3 world open, save and disconnect do) drops or defers the nested events. No runtime callback invokes a blocking host operation.

B's research native bootstrap calls `FreeLibrary` immediately after `shutdown()`, which violates rule 1. This is a further reason not to reuse that ABI. [Findings](../../research/NATIVE_GAME_INTEGRATION_FINDINGS.md)

## Amendment 2026-11-29: Runtime V1.0 errata

Errata 1.0.1 clarifies the Runtime V1.0 wording. Policy and ABI 1.0 are unchanged. The S02 and S03 consumers agreed CE-01 through CE-07. S01 review raised CE-08 through CE-10. S04 consumes all ten clarifications. [Runtime V1 errata](../../../contracts/runtime/RUNTIME_V1.md#errata-101-wording-only)

## Amendment 2026-11-29

OD-09 binds the overlay to the runtime session, independent of ClickGUI visibility. The ClickGUI configures the runtime. Diagnostic rendering must work with the GUI open and closed and during lifecycle transitions. OD-10 approves the unified C ABI. Runtime remains free of network, provisioning, verification keys and service knowledge. Existing ABI, quiescence, capture restoration and no-unload-while-active rules continue to apply. [Owner decisions](../../OWNER_DECISIONS.md) · [Acceptance](../../quality/TEST_STRATEGY.md)
