# ADR-003 · One host-owned C runtime contract

**Status** · Recommended. S00 owns the specification and the compatibility fixtures.

Use fixed-width, sized C tables and opaque handles with negotiated ABI major/minor and explicit host capabilities. Keep the strong lifetime and ownership split from Motchi's table and the host-owned lifecycle from `DemoRuntime`. Replace the JavaVM and update callbacks with scoped local host facts, input, readiness and structured errors. The native renderer owns frames. Use explicit borrowed/copied data and free-by-owner rules, typed cancellation and quiescence. The initial contract is exercised in a single native executable. Separate startup IPC never crosses the frame path.

Reusing the native ABI as written would bring JVMTI assumptions, updater/health coupling and no explicit frame/input contract. Using Java `DemoRuntime` as the product contract would place rendering and widget lifecycle behind a runtime bridge and double ownership. Runtime-only diagnostics and fault handling remain host-specific at the edge. Verify both language layouts, version skew, stop-vs-init and no callback after destroy. [Operations and threading](../ARCHITECTURE.md#runtime-v1)
