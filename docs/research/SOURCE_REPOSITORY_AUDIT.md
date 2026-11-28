# Source repository audit · P00

**Date** · 2026-11-28. Read-only source discovery, contract review, dependency inspection and archived evidence spot checks. No reference binaries ran. No reference source, primary game installation, infrastructure, credential or signing key changed.

| ID | Reference root and source identity |
| --- | --- |
| A | Local `MOTCHI_REFERENCE_A` root. The supplied snapshot has no Git metadata. `motchi.properties` identifies runtime/bootstrap 0.1.0 and API 1. File fingerprints below describe supplied bytes. |
| B | Local `MOTCHI_REFERENCE_B` root. HEAD `3aeae9946625fc26da666734322f2cb590fd6785`, with modified tracked implementation and untracked reports, fixtures and evidence. Findings refer to the supplied working tree. Archived class-entry equivalence does not establish clean release provenance. |

## A · Native Motchi

| Area | Reviewed locations | Code and evidence |
| --- | --- | --- |
| Project | `AGENTS.md`, `README.md`, `ARCHITECTURE_RESEARCH.md`, `motchi.properties`, `LICENSE`, `THIRD_PARTY_NOTICES.md`, all seven `docs/` files | MIT with notice retention. Existing bootstrap/runtime split is real. Product plan removes the historical JVM startup assumption from the reusable runtime. |
| Bootstrap and host | `native/src/{bootstrap,host,agent,jvm,mc}/` | Sized ABI 1, single runtime export, JVM pointer, startup error isolation, 26.3 line and binding checks. Routing distinguishes game and widget focus, cancels capture on loss and preserves paired releases. JVMTI and version-specific bindings stay archived. Fake-game scope is not real compatibility. |
| Rendering and overlay | `native/src/{gfx,overlay}/`, `native/harness/` | D3D12/DComp separate click-through non-activating overlay, monitor-aware resource choice, one batch of 64-byte instances, two mapped frame resources, fence-gated reuse, DirectWrite 1,024² glyph atlas, dirty upload/clip, backoff on device loss, scoped focus/window tracking. GPU resource disposal needs confirmed retirement. Logs show harness scope only. |
| UI, model and settings | `native/src/{clickgui,ui,app,core}/` | Real widgets and settings, cached layers, granular invalidation and elapsed-time animation. Native monitor reports overlay FPS. The demo catalog has no shipping game FPS Display. Existing config accepts unversioned v1 and loads recognizable future fields after copying the original. Product proposes read-only handling of future schemas. |
| Update, build and release | `native/src/update/`, `native/CMakeLists.txt`, `native/CMakePresets.json`, `native/build.ps1`, `native/cmake/`, `tools/{release,dev,install}/` | JSON/base64 Ed25519 envelope, exact size and SHA-256, local state sequence with equal sequence accepted, no signed expiry field in current manifest parser. Legacy probation may roll back to older signed payload. Test bootstrap and production link seams differ. Static CRT, CFG/CET/ASLR/DEP and build-time HLSL. Existing JDK build requirement is primarily headers, JVM fixtures and signing tool. |
| Evidence | `native/build/release/Testing/Temporary/LastTest.log`, `docs/BENCHMARKS.md`, `native/tests/` | Archived release run has 10/10 CTest cases, 106 unit cases and zero failures. Harness records 15 repeated restarts and fake JVM cases exercise verified load, hang and inert outcomes. No fresh P00 execution. |

### Native design anchors and discrepancies

- `native/src/ui/theme.cpp` defines 167 DIP columns, 4.5 DIP spacing, 24 DIP headers, 18 DIP module rows, 2.5 DIP row spacing, and 12.5/11.5/10.5/9.5 DIP header/module/setting/small fonts. `theme.h` uses accent `#5B2CEB`, panel `#030303` and primary text `#E5E4E9`. `native/src/clickgui/click_gui.cpp` includes a 0.55 s tooltip delay. Preserve exact defaults and behavior from source. Theme separates color/metrics revisions. Scaling uses max of DPI/96 and height/1080, user scale, fit and quantization. Panel dragging preserves moved placement, and some widget drags cancel without commit. Both rules need fixtures.
- `docs/BENCHMARKS.md` says current game frame-time measurements are absent, though the target table contains game FPS percentages. Treat native results as standalone harness evidence.
- `docs/DEVELOPMENT.md` mixes source and generated version-header paths. Templates live at `native/src/version.h.in` and `native/src/update/release_keys.h.in`, while outputs are below `generated/motchi/`.
- The broad unchanged-reuse suggestion in `ARCHITECTURE_RESEARCH.md` abstracts over the actual overlay/input/window composition and configuration wiring. Retain leaf UI and graphics, adapt ownership and host-facing code.

## B · Staged runtime research

Start with `plan.md`, `README.md`, `docs/poc/` and `deploy/poc/README.md`. Required final, architecture, security, release, validation and handoff documents are individually fingerprinted below. The earlier requirements matrix describes first-render network work and temporary JARs in a historical Java demo. The final staged path provisions before rendering and uses in-memory archive bytes. Do not combine those timelines. Final verdicts are conditional GO for product engineering, canonical Stage 0/G2 and canonical G4 BLOCKED / NO-GO, reference G3/G4 BLOCKED and production NO-GO. The final report records completed independent G3 review with acceptance gaps. Older `VALIDATION.md` and `SECURITY_BACKLOG_STATUS.md` describe review as pending. The latest handoff governs.

| Area | Reviewed locations | Code and evidence |
| --- | --- | --- |
| Runtime and rendering | `clickgui/src/poc/clickgui/{runtime,render,gui,hud,input,settings,modules}/` | Parent-owned Java runtime lifecycle and data types, minimal draw interface, host-owned OpenGL context. PoC UI is less extensive. Port FPS behavior and test expectations, retaining one native model and renderer. |
| Provisioning | `clickgui/provision/src/poc/provision/`, `scripts/{verify-staged-demo-loader,launch-staged-demo}.ps1` | Independently trusted verifier pins host, origin and signed loader bytes. Strict HTTPS identity, no redirects/proxies in staged transport, signed ECDSA P-256 exact catalog digest and sequence, 24 h max signed validity, compatibility/channel floor, exact size/hash/descriptor, child-defined implementation check. Close transport before init and publish once after init. Trusted code uses host JVM privileges. |
| Archive and host | `clickgui/provision/src/poc/provision/{PayloadClassLoader,ProvisionedRuntime}.java`, `clickgui/src/poc/clickgui/hook/`, `clickgui/staged-host/` | Staged in-memory reader uses 1,024 entries, 8 MiB per entry and 16 MiB aggregate. Executable suite covers unsafe path, host type and one expansion bound. Full archive corpus and class unloading remain open. `ProvisionedRuntime` also supports and documents a legacy temporary file, unlike staged mode. `RuntimeSource` handles late publication. Concurrent callback drain and relative-mode exception containment remain open. |
| Backend | `clickgui/provision/staging/poc/provision/StagingBackend.java`, `deploy/poc/StagedDemo.Caddyfile` | 600,000 PBKDF2-HMAC-SHA256 iterations, dummy hash, 256-bit token with digest storage, ten-minute expiry, static grants, immutable inventory and route authorization. F-01 in `reserveAttempt` increments shared budget before checking alias. One-CPU KDF bounding and layered header enforcement pass in scope. App enforces 64 fields/16,384 parsed characters. Ingress configured 8 KiB with effective boundary 12,288 bytes in the tested case. Live 64-session cap, live withdrawal and operator revocation remain open. |
| Release and QA | `deploy/poc/`, `scripts/build-staged-demo.ps1`, `scripts/build-provision.ps1`, `tests/` | Current promotion has separately atomic pointer and gate steps with interruption risk. Prior pair recovery from caught failure passed, hard interruption did not run. Trusted launch prep writes mutable paths before eventual launch. Fixtures isolate sign-in, expiry, corrupt downloads, loopback, host lifecycle, GL and performance assumptions. |
| Provenance and licensing | `tests/verify-final-artifacts.ps1`, `tests/review-staged-candidate.ps1`, B tracked and working-tree file inventory | Reported 131 rebuilt class entry hashes agree in scope. No broad B license grant or root license file found. Use behavioral requirements and independently authored fixtures while rights are unresolved. Treat screenshots/tests as subject to the same decision. |

### Representative B evidence

- `build/session-02e-fix-002/` contains staged host, staged loader, backend, policy and inventory. The final audited signed sequence is 2026112805. The reference handoff retains the approved inventory and catalog identities.
- `evidence/poc/20261128-session-02e-fix/staged-loader-tests-2805.log` records scoped executable cases, with 40/40 in the final report. Handoff also records 40 frozen/final checks, 25 candidate checks and additional local admission run. `remote-2805.log` contains 12 PASS lines. `ct-faults-2805.log` covers seven directed cases. `ct-limits-2805-correlation.log` includes request-ID joins.
- `evidence/poc/20261128-session-02e-fix/2805-game-idle.log` and `2805-game-idle-control.log` contrast 76/76 benign GUI-only samples and an expected-fail control. Final channel spot checks are scoped to one Win11 x64/Temurin 25.0.5.1/Minecraft 26.3 environment. Interactive Swing and GL fault evidence are earlier.
- `evidence/poc/20261128-session-02e/benchmark/measurements.csv`, `evidence/poc/20261128-session-02e/soak/summary.txt`, and `evidence/poc/20261128-session-02e-fix/uncapped-2805/measurements.csv` support separate 2801, 2803 and 2805 statements. See [performance budgets](../quality/PERFORMANCE_BUDGETS.md).

## Source B reuse rights inventory

OD-06 is pending. The supplied B tree and tracked history did not disclose a broad license grant. The history records a research identity and does not establish legal ownership. The groups below for which the owner may have authored or commissioned code are candidate first-party material. Confirm that status and a file-specific grant before copying. Use the existing migration matrix and file-level fingerprints for exact paths and hashes. Copy cleared, fit-for-purpose verified implementations when practical, while preserving required notices. Do not broaden scope or rewrite a validated implementation simply because the rights check is pending.

| Classification | Exact locations or file groups | Reuse constraint and owner evidence needed |
| --- | --- | --- |
| Candidate owner-authored runtime and contracts | `clickgui/src/poc/clickgui/{runtime,render,input,settings,modules,hud,gui}/` | Confirm authorship/grant and approved source digests before copying `DemoRuntime.java`, FPS behavior, contracts or reusable helpers. Native A visuals remain authoritative. |
| Candidate owner-authored verifier, provisioning and service | `clickgui/provision/src/poc/provision/`, `clickgui/provision/staging/poc/provision/StagingBackend.java`, `scripts/verify-staged-demo-loader.ps1` | Establish rights for `Backend.java`, `SecureBootstrapLoader.java`, `ProvisioningClient.java`, `ProvisionedRuntime.java`, `PayloadClassLoader.java`, `Manifest.java`, `ReleasePolicy.java`, `Signing.java`, `HostInfo.java` and adjacent parser/transport utilities individually. Reuse only compatible verified behavior after review. Retain TUF and the selected native boundary. |
| Candidate owner-authored host and tooling | `clickgui/src/poc/clickgui/hook/`, `clickgui/staged-host/`, `scripts/`, `deploy/poc/` | Review authorship, security suitability and notices independently. The adapter mechanisms and environment-specific tooling remain research-only, even when rights are established. No hardcoded research routing or access details transfer. |
| Historical fixtures and experiment sources | `tests/java/poc/`, `tests/` PowerShell runners, `java-test/`, `experiments/`, `abi/`, `bootstrap/`, `runtime/`, `server/`, `gui/` | Authorship of bespoke fixtures is unconfirmed. Historical injections, debugger probes, mock auth, test keys, fixture accounts and sample protected artifacts remain excluded. Author isolated product tests from observable cases until rights are verified. |
| Third-party dependencies and provided assets | `scripts/build-staged-demo.ps1`, `scripts/build-clickgui.ps1`, `clickgui/src/poc/clickgui/hook/{Hooks,GlRenderContext,SdlTransformer}.java` | B compiles against LWJGL 3.4.3 core/OpenGL/STB/SDL bindings from Prism and uses OpenJDK 25 APIs; Minecraft and Prism assets/runtime have separate provenance. Verify original licenses and redistribution scope for each dependency if ever adopted. Owner approval of B's own code cannot grant third-party rights. |
| Generated outputs, screenshots and evidence | `build/`, `runtime-builds/`, `clickgui/screenshots/`, `evidence/` | Generated binaries, JDK/runtime assets, signed bundles, raw logs and screenshot captures remain external. Their rights and sensitive data contributors vary. Use sanitized observations and exact validated build reconstruction instead of copying artifacts. |

Use `MOTCHI_REFERENCE_A` and `MOTCHI_REFERENCE_B` or an ignored local path configuration to locate the two references outside the product worktree. Document the approved path relative to each reference and its digest, license and importer. Never add the reference directory or an absolute workstation path to a commit. [Git workflow](../development/GIT_WORKFLOW.md)

## Generated and historical scope

A includes `build.zip`, `build/release/` and `native/build/release/` with roughly 200 files across the build trees, including generated headers, CMake/Ninja files, binaries, test reports and fake classes. B `build/` contains 5,776 files, with 525 more in `evidence/`, plus screenshots and `runtime-builds/`. The final handoff records historical research infrastructure including CT 600. No live status was measured. Retain hostnames, access details and logs only in the read-only research archive. B's root `abi/`, `bootstrap/`, `runtime/`, `server/`, `gui/`, `java-test/` and `experiments/` are historical. Review limited to startup limitations, historical trust formats and artifact classification. Build products, paired keys, game assets and legacy debugger experiment sources stay in the reference trees.

## Remaining evidence

Native baseline images/geometry and exact toolchain must be qualified before modifying the renderer. P0 records rights and immutable source imports. P2 qualifies TUF and Windows launch file identity. P3 closes service P1 findings. Cold runs, final-artifact lifecycle, compatible host evidence, stronger performance and independent distribution acceptance require future qualifying runs. [Migration matrix](../architecture/COMPONENT_MIGRATION.md) · [Open decisions](../OPEN_DECISIONS.md)

**Addendum · 2026-11-29.** B Session 02G compiled the A rendering files listed above, with byte-identical fingerprints, into a research DLL. It then ran that DLL inside a live Minecraft 26.3 process through an unapproved research harness. This produced real-process GPU retirement evidence, fullscreen-mode data and an A `OverlayWindow` close defect. Session 02G's files are uncommitted additions outside the B inventory above and remain subject to OD-06. [Native game integration findings](NATIVE_GAME_INTEGRATION_FINDINGS.md)

## File-level inspection inventory

Rows record structural reads with line count, abbreviated SHA-256 and selected local dependencies. A row identifies the supplied bytes and their structure. Semantic findings and representative test evidence are recorded above.

### A native and associated docs/tools · 184 files

| Source path | Lines | SHA-256 prefix | Selected local dependencies |
| --- | ---: | --- | --- |
| `docs/ARCHITECTURE.md` | 245 | `0aca28c9f7fe` | — |
| `docs/BENCHMARKS.md` | 83 | `22497a85d3ea` | — |
| `docs/BOOTSTRAP.md` | 174 | `16e5ca37b247` | — |
| `docs/DEVELOPMENT.md` | 142 | `172ef80361e6` | — |
| `docs/INSTALL.md` | 98 | `a82b854796dc` | — |
| `docs/RELEASING.md` | 103 | `1d7b71451f59` | — |
| `docs/UPDATER.md` | 121 | `6fe5960c9720` | — |
| `native/cmake/Hardening.cmake` | 29 | `9bd69c7bfe68` | — |
| `native/cmake/Shaders.cmake` | 16 | `e35b2f4b91dd` | — |
| `native/harness/benchmark.cpp` | 575 | `aaa16574f8de` | core/platform.h, core/clock.h, harness/harness.h, overlay/api.h |
| `native/harness/harness.h` | 31 | `6388d7dce4a7` | core/platform.h, overlay/api.h |
| `native/harness/main.cpp` | 322 | `b55a20253dd6` | core/platform.h, core/utf.h, harness/harness.h, overlay/api.h, ui/input.h |
| `native/src/agent/agent.cpp` | 432 | `82109293a553` | agent/agent.h, agent/window_finder.h, core/crash.h, core/log.h, motchi/version.h, overlay/api.h |
| `native/src/agent/agent.h` | 88 | `5e7c8fc18623` | agent/input_router.h, host/abi.h, host/options.h, jvm/jvm.h, mc/compat.h, mc/hooks.h |
| `native/src/agent/input_router.cpp` | 124 | `5c97bca5488f` | agent/input_router.h, app/demo_modules.h, core/log.h, core/utf.h |
| `native/src/agent/input_router.h` | 83 | `35f0b281fb61` | overlay/api.h |
| `native/src/agent/runtime_main.cpp` | 67 | `9d9dd64b978d` | agent/agent.h, core/log.h, host/abi.h, motchi/version.h, overlay/api.h |
| `native/src/agent/runtime.rc` | 30 | `168a4a730e2f` | motchi/version.h |
| `native/src/agent/window_finder.cpp` | 67 | `9ec5662416c5` | agent/window_finder.h, core/log.h |
| `native/src/agent/window_finder.h` | 14 | `ad1183c1582c` | core/platform.h |
| `native/src/app/config_store.cpp` | 354 | `65e7a29f5f0a` | app/config_store.h, core/log.h, core/platform.h, core/utf.h |
| `native/src/app/config_store.h` | 88 | `a330005b98f6` | app/module_registry.h, app/persistence.h, core/json.h |
| `native/src/app/demo_modules.cpp` | 144 | `ee473db7ffd0` | app/demo_modules.h |
| `native/src/app/demo_modules.h` | 36 | `65d4d5a6fffd` | app/module_registry.h |
| `native/src/app/module_registry.cpp` | 148 | `dd88cf79a563` | app/module_registry.h |
| `native/src/app/module_registry.h` | 100 | `6c0318101e4a` | app/setting.h |
| `native/src/app/notifications.cpp` | 32 | `c85eaa564ee4` | app/notifications.h |
| `native/src/app/notifications.h` | 44 | `2f532fe474e0` | — |
| `native/src/app/persistence.cpp` | 145 | `1720e93255be` | app/persistence.h, core/log.h, core/thread.h |
| `native/src/app/persistence.h` | 72 | `f970fa4b1554` | core/platform.h |
| `native/src/app/setting.cpp` | 205 | `18d437490f19` | app/setting.h, app/module_registry.h, core/utf.h |
| `native/src/app/setting.h` | 278 | `d7fa5819b759` | core/color.h, core/json.h |
| `native/src/bootstrap/bootstrap_main.cpp` | 50 | `f1a28ec7720b` | bootstrap/bootstrap.h |
| `native/src/bootstrap/bootstrap.cpp` | 239 | `d589ff08611a` | bootstrap/bootstrap.h, core/crash.h, core/log.h, host/test_hooks.h, motchi/version.h, motchi/release_keys.h, update/fs.h |
| `native/src/bootstrap/bootstrap.h` | 64 | `cca680b8dede` | bootstrap/loader.h, host/abi.h, host/options.h, update/store.h, update/updater.h |
| `native/src/bootstrap/bootstrap.rc` | 30 | `04ddd2cd3a0f` | motchi/version.h |
| `native/src/bootstrap/loader.cpp` | 76 | `d11004b9ed11` | bootstrap/loader.h, core/crash.h, update/fs.h, update/sha.h |
| `native/src/bootstrap/loader.h` | 28 | `48f10cc2a64a` | core/platform.h, host/abi.h, update/result.h, update/store.h |
| `native/src/clickgui/category_panel.cpp` | 161 | `269368189d3c` | clickgui/category_panel.h |
| `native/src/clickgui/category_panel.h` | 57 | `83c7961125f1` | app/config_store.h, app/module_registry.h, clickgui/module_row.h, ui/widget.h |
| `native/src/clickgui/click_gui.cpp` | 392 | `f10d0112134c` | clickgui/click_gui.h |
| `native/src/clickgui/click_gui.h` | 144 | `3562d8a65404` | app/config_store.h, app/module_registry.h, clickgui/category_panel.h, clickgui/search_bar.h, ui/widget.h |
| `native/src/clickgui/module_row.cpp` | 146 | `d9395826032d` | clickgui/module_row.h, app/setting.h, ui/widgets/setting_factory.h |
| `native/src/clickgui/module_row.h` | 44 | `99b99a2da007` | app/module_registry.h, ui/widget.h |
| `native/src/clickgui/search_bar.cpp` | 114 | `4e7cb668f64f` | clickgui/search_bar.h |
| `native/src/clickgui/search_bar.h` | 55 | `a4c688e7ac0d` | ui/widget.h, ui/widgets/text_field.h |
| `native/src/core/clock.h` | 34 | `917a983a9375` | core/platform.h |
| `native/src/core/color.cpp` | 98 | `8f9ad948f2e0` | core/color.h |
| `native/src/core/color.h` | 48 | `f71ecc1b5a7a` | — |
| `native/src/core/crash.cpp` | 68 | `8c7d623327b1` | core/crash.h, core/log.h |
| `native/src/core/crash.h` | 18 | `4a3723d6b916` | core/platform.h |
| `native/src/core/event_queue.h` | 78 | `aaa3299a1bdc` | core/platform.h |
| `native/src/core/geometry.h` | 46 | `9252bca59eb7` | — |
| `native/src/core/json.cpp` | 396 | `19eed16bfa45` | core/json.h, core/utf.h |
| `native/src/core/json.h` | 68 | `8b9bbd8e4da6` | — |
| `native/src/core/log.cpp` | 144 | `73f76eecbd40` | core/log.h, core/platform.h |
| `native/src/core/log.h` | 52 | `73f6c52b44bc` | — |
| `native/src/core/platform.h` | 54 | `4f3f99c9c30c` | — |
| `native/src/core/thread.cpp` | 61 | `dca7b2d997b3` | core/thread.h |
| `native/src/core/thread.h` | 18 | `205a0da470df` | core/platform.h |
| `native/src/core/utf.cpp` | 109 | `0d8768860d83` | core/utf.h, core/platform.h |
| `native/src/core/utf.h` | 24 | `67778e287edf` | — |
| `native/src/gfx/composition_surface.cpp` | 154 | `7303455dfe0a` | gfx/composition_surface.h, core/log.h |
| `native/src/gfx/composition_surface.h` | 71 | `eb6c9090934a` | gfx/gpu_device.h |
| `native/src/gfx/draw_list.cpp` | 124 | `e51941caf001` | gfx/draw_list.h |
| `native/src/gfx/draw_list.h` | 70 | `d3d8caf7e7fc` | core/color.h, core/geometry.h, gfx/gpu_types.h |
| `native/src/gfx/gpu_device.cpp` | 190 | `f25e83cdb5f6` | gfx/gpu_device.h, core/log.h, core/utf.h |
| `native/src/gfx/gpu_device.h` | 77 | `923bfde26dac` | core/platform.h |
| `native/src/gfx/gpu_types.h` | 30 | `232fa66a3734` | — |
| `native/src/gfx/renderer.cpp` | 423 | `ebfe22836b68` | gfx/renderer.h, core/log.h, g_uiPS.h, g_uiVS.h |
| `native/src/gfx/renderer.h` | 105 | `715240819403` | core/geometry.h, gfx/composition_surface.h, gfx/gpu_device.h, gfx/gpu_types.h |
| `native/src/gfx/shaders/ui.hlsl` | 134 | `4cd55237b71d` | — |
| `native/src/gfx/text_system.cpp` | 331 | `f115cd09e6b6` | gfx/text_system.h, core/log.h, core/utf.h |
| `native/src/gfx/text_system.h` | 103 | `3ca13c98643c` | core/color.h, core/platform.h, gfx/draw_list.h, gfx/renderer.h |
| `native/src/host/abi.h` | 61 | `2600f883f49d` | — |
| `native/src/host/options.cpp` | 65 | `803ffcfa9885` | host/options.h, host/test_hooks.h, core/platform.h |
| `native/src/host/options.h` | 54 | `35020f42a12e` | — |
| `native/src/host/test_hooks_off.cpp` | 10 | `8ea51bc77813` | host/test_hooks.h |
| `native/src/host/test_hooks_on.cpp` | 56 | `9bd977998626` | host/test_hooks.h, update/bytes.h, update/manifest.h |
| `native/src/host/test_hooks.h` | 25 | `6c467189937d` | host/options.h, update/updater.h |
| `native/src/jvm/jvm.cpp` | 228 | `7af79131c9c9` | jvm/jvm.h, core/log.h, core/platform.h |
| `native/src/jvm/jvm.h` | 248 | `be5f4f78979f` | — |
| `native/src/mc/compat.cpp` | 265 | `748e49eec57f` | mc/compat.h, core/log.h, mc/version_line.h |
| `native/src/mc/compat.h` | 115 | `b56b73e459ad` | jvm/jvm.h |
| `native/src/mc/hooks.cpp` | 151 | `fbbd1e7c6db2` | mc/hooks.h, core/log.h, core/platform.h |
| `native/src/mc/hooks.h` | 94 | `e9d017e80efa` | jvm/jvm.h, mc/compat.h |
| `native/src/mc/version_line.h` | 16 | `e5e4d943f13f` | — |
| `native/src/overlay/api.cpp` | 120 | `75aa6c7c5db6` | overlay/api.h, core/log.h, overlay/overlay_host.h |
| `native/src/overlay/api.h` | 112 | `dff3e74c70da` | core/platform.h |
| `native/src/overlay/frame_scheduler.h` | 41 | `e58490b7498f` | — |
| `native/src/overlay/hud_layers.cpp` | 94 | `0716597ef1d8` | overlay/hud_layers.h |
| `native/src/overlay/hud_layers.h` | 61 | `e8ebde638f0d` | app/notifications.h, ui/widget.h |
| `native/src/overlay/overlay_host.cpp` | 1155 | `c66d061528a8` | overlay/overlay_host.h, app/config_store.h, app/demo_modules.h, app/module_registry.h, app/notifications.h, app/persistence.h, clickgui/click_gui.h, core/clock.h, core/crash.h, core/log.h, core/thread.h, gfx/composition_surface.h, gfx/gpu_device.h, gfx/renderer.h, gfx/text_system.h, overlay/frame_scheduler.h, overlay/hud_layers.h, overlay/overlay_window.h, ui/animation.h, ui/theme.h, ui/widget.h, motchi/version.h |
| `native/src/overlay/overlay_host.h` | 118 | `5414d8c9b74d` | core/event_queue.h, core/platform.h, gfx/renderer.h, overlay/api.h |
| `native/src/overlay/overlay_window.cpp` | 138 | `11f6eac78d2a` | overlay/overlay_window.h, core/log.h |
| `native/src/overlay/overlay_window.h` | 55 | `51e00fc9e52e` | core/platform.h |
| `native/src/ui/animation.cpp` | 98 | `07f3ff3f2dd5` | ui/animation.h |
| `native/src/ui/animation.h` | 86 | `186c579f01e0` | — |
| `native/src/ui/input.cpp` | 72 | `6dfb7c6afd26` | ui/input.h |
| `native/src/ui/input.h` | 49 | `b5182649b27e` | core/geometry.h |
| `native/src/ui/theme.cpp` | 84 | `829c950a6fad` | ui/theme.h |
| `native/src/ui/theme.h` | 73 | `81ce248d4e0e` | core/color.h |
| `native/src/ui/widget.cpp` | 177 | `a0a7c8ed474b` | ui/widget.h, app/setting.h, core/platform.h, core/utf.h |
| `native/src/ui/widget.h` | 257 | `6ea2576c760a` | core/geometry.h, gfx/draw_list.h, gfx/text_system.h, ui/animation.h, ui/input.h, ui/theme.h |
| `native/src/ui/widgets/basic_widgets.cpp` | 163 | `bc980558fed8` | ui/widgets/basic_widgets.h |
| `native/src/ui/widgets/basic_widgets.h` | 79 | `48bade9325be` | app/setting.h, ui/widget.h |
| `native/src/ui/widgets/color_picker.cpp` | 224 | `ea6ecefca0fa` | ui/widgets/color_picker.h |
| `native/src/ui/widgets/color_picker.h` | 57 | `e7b94a955095` | app/setting.h, ui/widget.h, ui/widgets/text_field.h |
| `native/src/ui/widgets/dropdown.cpp` | 128 | `a31182aa1555` | ui/widgets/dropdown.h |
| `native/src/ui/widgets/dropdown.h` | 40 | `61d02189106a` | app/setting.h, ui/widget.h |
| `native/src/ui/widgets/preset_bar.cpp` | 215 | `0daa820d33a4` | ui/widgets/preset_bar.h |
| `native/src/ui/widgets/preset_bar.h` | 57 | `d6a9c808412a` | app/config_store.h, app/setting.h, ui/widget.h, ui/widgets/basic_widgets.h, ui/widgets/text_field.h |
| `native/src/ui/widgets/setting_factory.cpp` | 31 | `f31aa233e089` | ui/widgets/setting_factory.h, ui/widgets/basic_widgets.h, ui/widgets/color_picker.h, ui/widgets/dropdown.h, ui/widgets/preset_bar.h, ui/widgets/setting_group.h, ui/widgets/slider.h, ui/widgets/text_field.h |
| `native/src/ui/widgets/setting_factory.h` | 12 | `327d8d047ff4` | app/setting.h, ui/widget.h |
| `native/src/ui/widgets/setting_group.cpp` | 81 | `8a3fbe200a40` | ui/widgets/setting_group.h, ui/widgets/setting_factory.h |
| `native/src/ui/widgets/setting_group.h` | 36 | `c5b95edbc830` | app/setting.h, ui/widget.h |
| `native/src/ui/widgets/slider.cpp` | 150 | `899d1593d683` | ui/widgets/slider.h |
| `native/src/ui/widgets/slider.h` | 55 | `4b68ff049fc2` | app/setting.h, ui/widget.h |
| `native/src/ui/widgets/text_field.cpp` | 264 | `bb5d5d772b6c` | ui/widgets/text_field.h, core/utf.h |
| `native/src/ui/widgets/text_field.h` | 72 | `c340b3599db0` | app/setting.h, ui/widget.h |
| `native/src/update/bytes.cpp` | 104 | `00be8dd69736` | update/bytes.h |
| `native/src/update/bytes.h` | 20 | `24dfe5664692` | — |
| `native/src/update/ed25519_internal.h` | 15 | `d13970c08ea9` | — |
| `native/src/update/ed25519_sign.cpp` | 56 | `f3adea9cf770` | update/ed25519_sign.h, update/ed25519_internal.h, update/sha.h |
| `native/src/update/ed25519_sign.h` | 14 | `032a26187e6f` | — |
| `native/src/update/ed25519.cpp` | 359 | `b5474688ed41` | update/ed25519.h, update/ed25519_internal.h, update/sha.h |
| `native/src/update/ed25519.h` | 24 | `ea0af16bd00b` | — |
| `native/src/update/fs.cpp` | 208 | `ed29fbf3c03c` | update/fs.h, core/platform.h |
| `native/src/update/fs.h` | 57 | `c047a9b7eb2c` | update/result.h |
| `native/src/update/http.cpp` | 303 | `cf4ffe128658` | update/http.h |
| `native/src/update/http.h` | 53 | `57c519141d5b` | update/result.h, update/url.h |
| `native/src/update/manifest.cpp` | 258 | `2cdfd6fb7650` | update/manifest.h, core/json.h, update/bytes.h, update/ed25519.h, motchi/release_keys.h, update/semver.h |
| `native/src/update/manifest.h` | 86 | `df6f8853448f` | update/result.h, update/url.h |
| `native/src/update/plan.cpp` | 43 | `12cda3599c22` | update/plan.h, core/platform.h, mc/version_line.h, update/semver.h |
| `native/src/update/plan.h` | 45 | `8c048a7c22ae` | update/manifest.h, update/state.h |
| `native/src/update/release_keys.h.in` | 9 | `b47dfc549a88` | — |
| `native/src/update/result.h` | 57 | `a094a3147b38` | — |
| `native/src/update/semver.cpp` | 103 | `e8b15232c868` | update/semver.h |
| `native/src/update/semver.h` | 15 | `6aa25472f994` | — |
| `native/src/update/sha.cpp` | 80 | `7f291e158329` | update/sha.h, core/platform.h, update/bytes.h |
| `native/src/update/sha.h` | 40 | `23319ec41aa4` | — |
| `native/src/update/state.cpp` | 81 | `0b6fc3b85337` | update/state.h, core/json.h, update/fs.h |
| `native/src/update/state.h` | 45 | `606baf6828e6` | update/result.h |
| `native/src/update/store.cpp` | 290 | `95a564d0b680` | update/store.h, update/fs.h, update/semver.h, update/sha.h |
| `native/src/update/store.h` | 93 | `cdfeff2aefb4` | update/manifest.h, update/plan.h, update/state.h |
| `native/src/update/updater.cpp` | 365 | `b84720f6c500` | update/updater.h, core/log.h, core/thread.h, update/bytes.h, update/fs.h, update/http.h, update/semver.h, update/sha.h |
| `native/src/update/updater.h` | 93 | `a8c03682e16d` | core/platform.h, update/store.h |
| `native/src/update/url.cpp` | 77 | `02dcec2f2ec6` | update/url.h |
| `native/src/update/url.h` | 32 | `2a1c5f25e9cb` | — |
| `native/src/version.h.in` | 13 | `a9d38b28f029` | — |
| `native/tests/fake_runtime.cpp` | 92 | `ad6441ec5bb0` | host/abi.h, motchi/version.h |
| `native/tests/gui_fixture.h` | 116 | `622d90c2ea1b` | app/demo_modules.h, app/module_registry.h, clickgui/click_gui.h, gfx/text_system.h, ui/animation.h, ui/theme.h, ui/widget.h, ui/widgets/setting_group.h |
| `native/tests/jvm_harness.cpp` | 602 | `4aec268106bc` | core/platform.h, motchi/version.h, update/bytes.h, update/fs.h, update/sha.h, update/state.h, update/store.h, update_server.h, update_testutil.h |
| `native/tests/jvm/com/mojang/blaze3d/platform/Window.java` | 6 | `91614ab624c2` | — |
| `native/tests/jvm/motchi/test/FakeMain.java` | 144 | `6f22c4d497b2` | — |
| `native/tests/jvm/net/minecraft/client/gui/Gui.java` | 8 | `a5c419b786c7` | — |
| `native/tests/jvm/net/minecraft/client/gui/screens/Screen.java` | 4 | `007ea4c3f1b3` | — |
| `native/tests/jvm/net/minecraft/client/input/CharacterEvent.java` | 4 | `b6fda491a21f` | — |
| `native/tests/jvm/net/minecraft/client/input/KeyEvent.java` | 4 | `0fcd04a4a4aa` | — |
| `native/tests/jvm/net/minecraft/client/input/MouseButtonInfo.java` | 4 | `2dde9b76003a` | — |
| `native/tests/jvm/net/minecraft/client/KeyboardHandler.java` | 11 | `b088c86c46ed` | — |
| `native/tests/jvm/net/minecraft/client/KeyMapping.java` | 6 | `74048e16c8ea` | — |
| `native/tests/jvm/net/minecraft/client/Minecraft.java` | 17 | `8997fb72954b` | — |
| `native/tests/jvm/net/minecraft/client/MouseHandler.java` | 14 | `678ac0bd20bb` | — |
| `native/tests/jvm/net/minecraft/SharedConstants.java` | 12 | `fff56bca1d3d` | — |
| `native/tests/jvm/net/minecraft/WorldVersion.java` | 6 | `f4673c4e3917` | — |
| `native/tests/test_agent.cpp` | 294 | `e188abc8ef8d` | agent/input_router.h, host/options.h, mc/compat.h, test.h |
| `native/tests/test_bootstrap.cpp` | 227 | `fc6d8e34da57` | bootstrap/loader.h, motchi/version.h, test.h, update/store.h, update_testutil.h |
| `native/tests/test_core.cpp` | 110 | `47779dd45a1c` | app/config_store.h, core/color.h, core/event_queue.h, core/json.h, core/utf.h, test.h |
| `native/tests/test_main.cpp` | 34 | `f427d2b7ff45` | test.h |
| `native/tests/test_regressions.cpp` | 789 | `d6be1c9a9973` | app/config_store.h, app/persistence.h, core/event_queue.h, gfx/draw_list.h, gfx/gpu_types.h, gui_fixture.h, overlay/frame_scheduler.h, test.h, ui/widgets/color_picker.h, ui/widgets/dropdown.h, ui/widgets/slider.h, ui/widgets/text_field.h |
| `native/tests/test_ui.cpp` | 141 | `ea6e44947d58` | app/demo_modules.h, app/module_registry.h, app/notifications.h, test.h, ui/animation.h, ui/theme.h, ui/widgets/text_field.h |
| `native/tests/test_update_crypto.cpp` | 207 | `276e68725f36` | test.h, update/bytes.h, update/ed25519.h, update/ed25519_internal.h, update/ed25519_sign.h, update/semver.h, update/sha.h, update/url.h |
| `native/tests/test_update_flow.cpp` | 623 | `b139407fe733` | test.h, update/fs.h, update/store.h, update/updater.h, update_server.h, update_testutil.h |
| `native/tests/test_update_manifest.cpp` | 277 | `1945f15b6f06` | test.h, update/bytes.h, update/manifest.h, update_testutil.h |
| `native/tests/test_update_store.cpp` | 307 | `982cc6e21403` | test.h, update/fs.h, update/store.h, update_testutil.h |
| `native/tests/test.h` | 32 | `7b283f7a4dfc` | — |
| `native/tests/update_server.h` | 197 | `4e4b47c6c4c4` | — |
| `native/tests/update_testutil.h` | 220 | `7444f54e72cd` | core/json.h, core/platform.h, update/bytes.h, update/ed25519_sign.h, update/sha.h |
| `tools/dev/install-dev.ps1` | 94 | `d11461f11641` | — |
| `tools/dev/measure-starts.ps1` | 111 | `476f16e5a8d2` | — |
| `tools/install/install.ps1` | 91 | `41849c074d00` | — |
| `tools/release/release.ps1` | 332 | `844c68107fc3` | — |
| `tools/release/SignTool.java` | 118 | `e7008f6c650c` | — |

### B staged and associated tests/tools/docs · 127 files

| Source path | Lines | SHA-256 prefix | Selected local dependencies |
| --- | ---: | --- | --- |
| `clickgui/provision/src/poc/provision/AgentProvisioning.java` | 107 | `9e26d738c7e1` | poc.clickgui.runtime.DemoRuntime |
| `clickgui/provision/src/poc/provision/Backend.java` | 225 | `0d1b367cfaba` | — |
| `clickgui/provision/src/poc/provision/HostInfo.java` | 42 | `c02dc1614ed3` | — |
| `clickgui/provision/src/poc/provision/Json.java` | 161 | `712caca15c73` | — |
| `clickgui/provision/src/poc/provision/Manifest.java` | 166 | `a634b5a0a4ca` | — |
| `clickgui/provision/src/poc/provision/PayloadClassLoader.java` | 89 | `179e3398e0ae` | — |
| `clickgui/provision/src/poc/provision/ProvisionedRuntime.java` | 64 | `bde6e8324bb0` | poc.clickgui.runtime.DemoRuntime |
| `clickgui/provision/src/poc/provision/ProvisioningClient.java` | 171 | `a57b7c6e52b4` | poc.clickgui.runtime.DemoRuntime |
| `clickgui/provision/src/poc/provision/ProvisioningDemo.java` | 137 | `4ea34b188b0d` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.DemoRuntime |
| `clickgui/provision/src/poc/provision/ProvisioningException.java` | 11 | `4ef339086909` | — |
| `clickgui/provision/src/poc/provision/ReleasePolicy.java` | 91 | `d2bcacf23631` | — |
| `clickgui/provision/src/poc/provision/SecureBootstrapLoader.java` | 87 | `10645a5c3948` | — |
| `clickgui/provision/src/poc/provision/SemVer.java` | 62 | `1a109169a394` | — |
| `clickgui/provision/src/poc/provision/Signing.java` | 111 | `cec5d4116380` | — |
| `clickgui/provision/src/poc/provision/testbackend/TestBackend.java` | 205 | `7daf1565cbda` | com.sun.net.httpserver.Filter, com.sun.net.httpserver.HttpExchange, com.sun.net.httpserver.HttpServer, com.sun.net.httpserver.HttpsConfigurator, com.sun.net.httpserver.HttpsServer, poc.provision.Json, poc.provision.Manifest |
| `clickgui/provision/staging/poc/provision/StagingBackend.java` | 529 | `d87d5faa64f5` | com.sun.net.httpserver.Headers, com.sun.net.httpserver.HttpExchange, com.sun.net.httpserver.HttpServer |
| `clickgui/README.md` | 86 | `3fd12e24c324` | — |
| `clickgui/src/poc/clickgui/gui/CategoryPanel.java` | 52 | `3c849881bfa5` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Category, poc.clickgui.runtime.Module |
| `clickgui/src/poc/clickgui/gui/ClickGui.java` | 83 | `2c5e44967144` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Category, poc.clickgui.runtime.Module, poc.clickgui.runtime.ModuleRegistry |
| `clickgui/src/poc/clickgui/gui/ModuleRow.java` | 22 | `ed0e5409cb01` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Module |
| `clickgui/src/poc/clickgui/gui/SettingsPanel.java` | 251 | `0c6cb0f607d0` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Module, poc.clickgui.settings.Setting |
| `clickgui/src/poc/clickgui/gui/Theme.java` | 26 | `302539207a3f` | — |
| `clickgui/src/poc/clickgui/hook/GameActivity.java` | 51 | `7ddf7f6f9caf` | — |
| `clickgui/src/poc/clickgui/hook/GlRenderContext.java` | 323 | `86dc88681307` | poc.clickgui.render.RenderContext, org.lwjgl.sdl.SDLVideo, org.lwjgl.stb.STBEasyFont, org.lwjgl.system.MemoryStack, org.lwjgl.system.MemoryUtil |
| `clickgui/src/poc/clickgui/hook/Hooks.java` | 188 | `8a895200fdfc` | org.lwjgl.sdl.SDLEvents, org.lwjgl.sdl.SDLMouse, org.lwjgl.sdl.SDLScancode, org.lwjgl.sdl.SDLVideo, org.lwjgl.sdl.SDL_Event, org.lwjgl.sdl.SDL_KeyboardEvent, org.lwjgl.sdl.SDL_MouseButtonEvent, org.lwjgl.sdl.SDL_MouseMotionEvent, org.lwjgl.system.MemoryStack, poc.clickgui.runtime.DemoRuntime |
| `clickgui/src/poc/clickgui/hook/RuntimeSource.java` | 89 | `dcc9882fb423` | poc.clickgui.runtime.ClickGuiRuntime, poc.clickgui.runtime.DemoRuntime |
| `clickgui/src/poc/clickgui/hook/SdlClickGuiAgent.java` | 40 | `cf837e02b830` | — |
| `clickgui/src/poc/clickgui/hook/SdlTransformer.java` | 101 | `4785051d659e` | — |
| `clickgui/src/poc/clickgui/hud/HudRenderer.java` | 20 | `22b0b2f1781c` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Category, poc.clickgui.runtime.Module, poc.clickgui.runtime.ModuleRegistry |
| `clickgui/src/poc/clickgui/input/InputManager.java` | 15 | `3905e9bdbf5b` | — |
| `clickgui/src/poc/clickgui/modules/FpsDisplayModule.java` | 42 | `614560319889` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.Module, poc.clickgui.settings.Setting |
| `clickgui/src/poc/clickgui/render/RenderContext.java` | 32 | `f498f4dd9fac` | — |
| `clickgui/src/poc/clickgui/runtime/Category.java` | 19 | `281f7f26459c` | — |
| `clickgui/src/poc/clickgui/runtime/ClickGuiRuntime.java` | 79 | `8ee70fda1c92` | poc.clickgui.gui.ClickGui, poc.clickgui.hud.HudRenderer, poc.clickgui.input.InputManager, poc.clickgui.render.RenderContext |
| `clickgui/src/poc/clickgui/runtime/DemoRuntime.java` | 40 | `d88b7036f972` | poc.clickgui.render.RenderContext |
| `clickgui/src/poc/clickgui/runtime/Module.java` | 42 | `a3417c6147a7` | poc.clickgui.render.RenderContext, poc.clickgui.settings.Setting |
| `clickgui/src/poc/clickgui/runtime/ModuleRegistry.java` | 67 | `36f380ee1c9e` | poc.clickgui.modules.FpsDisplayModule, poc.clickgui.settings.Setting |
| `clickgui/src/poc/clickgui/settings/Setting.java` | 71 | `4458f44d895d` | — |
| `clickgui/staged-host/poc/clickgui/hook/InteractiveStage1.java` | 175 | `6972437290b9` | poc.provision.HostInfo, poc.provision.Json, poc.provision.ProvisioningException, poc.provision.SecureBootstrapLoader |
| `clickgui/staged-host/poc/clickgui/hook/StagingResolver.java` | 30 | `649a540f78dd` | — |
| `deploy/poc/check-health.sh` | 12 | `0fd82e6556b2` | — |
| `deploy/poc/deploy-staged-demo.sh` | 83 | `8e57260f3fb7` | — |
| `deploy/poc/jvmnative-poc-health.service` | 14 | `ad70d028fa87` | — |
| `deploy/poc/jvmnative-poc-health.timer` | 10 | `5d660adb2ef3` | — |
| `deploy/poc/jvmnative-poc-https.service` | 36 | `7b5510cea4fe` | — |
| `deploy/poc/jvmnative-poc.service` | 44 | `c0c8329dcf94` | — |
| `deploy/poc/promote-staged-demo.sh` | 127 | `fd16b1811b52` | — |
| `deploy/poc/README.md` | 82 | `433908d567e6` | — |
| `deploy/poc/StagedDemo.Caddyfile` | 35 | `471a8d39ab2c` | — |
| `docs/poc/ADR-001-CANONICAL-BOOTSTRAP.md` | 31 | `e783cd9a832b` | — |
| `docs/poc/API.md` | 56 | `cfd2d58fc510` | — |
| `docs/poc/FINAL_REPORT.md` | 89 | `6fbf31c3b8cc` | — |
| `docs/poc/handoffs/FINAL_HANDOFF.md` | 109 | `27efd1483b13` | — |
| `docs/poc/handoffs/SESSION-01.md` | 30 | `249b335d5485` | — |
| `docs/poc/handoffs/SESSION-02.md` | 40 | `e15c250602ec` | — |
| `docs/poc/handoffs/SESSION-02B.md` | 20 | `ab850f6b1eb8` | — |
| `docs/poc/handoffs/SESSION-02C.md` | 22 | `1ab40e937d97` | — |
| `docs/poc/handoffs/SESSION-02D.md` | 24 | `90ed62f80940` | — |
| `docs/poc/handoffs/SESSION-02E-FIX.md` | 58 | `eeb72d922bba` | — |
| `docs/poc/handoffs/SESSION-02E.md` | 99 | `09d860da371e` | — |
| `docs/poc/INDEPENDENT_BOOTSTRAP_REVIEW.md` | 64 | `e6477c73b0d3` | — |
| `docs/poc/INFRASTRUCTURE.md` | 54 | `53a43e15ebaf` | — |
| `docs/poc/LOADER_SECURITY_MODEL.md` | 36 | `079b49a44e1e` | — |
| `docs/poc/PERFORMANCE_BENCHMARK.md` | 103 | `72460be62241` | — |
| `docs/poc/PRODUCT_DEVELOPMENT_READINESS.md` | 28 | `3763be25ee23` | — |
| `docs/poc/RELEASE_UPDATE_POLICY.md` | 51 | `58d1dc99619a` | — |
| `docs/poc/RELIABILITY_REPORT.md` | 101 | `d881f43b9580` | — |
| `docs/poc/REQUIREMENTS_MATRIX.md` | 44 | `9b1961629d07` | — |
| `docs/poc/REUSABLE_COMPONENTS.md` | 47 | `af0278689af4` | — |
| `docs/poc/SECURITY_BACKLOG_STATUS.md` | 31 | `aa8fa538082d` | — |
| `docs/poc/STAGED_BOOTSTRAP_ARCHITECTURE.md` | 52 | `5a1c36e1d27d` | — |
| `docs/poc/STAGED_DEMO_RESULTS.md` | 80 | `833eb3ce46e3` | — |
| `docs/poc/THREAT_MODEL.md` | 32 | `0491ae50cb2d` | — |
| `docs/poc/VALIDATION.md` | 77 | `5813e125e8a8` | — |
| `scripts/audit-prism.ps1` | 170 | `d6c1586bddec` | — |
| `scripts/build-clickgui.ps1` | 64 | `258506248e97` | — |
| `scripts/build-provision-agent.ps1` | 113 | `ed46cd2b9830` | — |
| `scripts/build-provision.ps1` | 215 | `358f3f6e7117` | — |
| `scripts/build-staged-demo.ps1` | 90 | `cbf84770223f` | — |
| `scripts/build.ps1` | 84 | `e3409a19a43e` | — |
| `scripts/common.ps1` | 234 | `497f9321e341` | — |
| `scripts/connect-staged-demo.ps1` | 12 | `8f747476c315` | — |
| `scripts/launch-staged-demo.ps1` | 174 | `00d0c46da6cc` | — |
| `scripts/mc-helpers.ps1` | 92 | `6beca52529af` | — |
| `scripts/measure.ps1` | 130 | `01a9780ef564` | — |
| `scripts/provision-demo.ps1` | 80 | `696a2208b60f` | — |
| `scripts/release.ps1` | 109 | `e353f6c6493f` | — |
| `scripts/run-server.ps1` | 22 | `b4206786fa03` | — |
| `scripts/run-tests.ps1` | 75 | `039197d41322` | — |
| `scripts/test-staged-loader.ps1` | 63 | `21f2fe4568c2` | — |
| `scripts/test-staged-remote.ps1` | 42 | `f4ee33b23752` | — |
| `scripts/verify-staged-demo-loader.ps1` | 30 | `9c8c633945fc` | — |
| `tests/10-startup-mechanisms.tests.ps1` | 165 | `7a5188c6c1e6` | — |
| `tests/20-server.tests.ps1` | 62 | `a81f5b14d559` | — |
| `tests/30-negotiation.tests.ps1` | 118 | `0640a204dd8c` | — |
| `tests/40-jdwp-attach.tests.ps1` | 77 | `e834f40e1dd0` | — |
| `tests/50-lifecycle.tests.ps1` | 94 | `4599ba4bb07a` | — |
| `tests/60-jdwp-outbound.tests.ps1` | 163 | `20291dc67130` | — |
| `tests/70-clickgui.tests.ps1` | 73 | `922c7af5b332` | — |
| `tests/75-release.tests.ps1` | 338 | `fe02ede905c8` | — |
| `tests/80-bootstrap.tests.ps1` | 375 | `60956ddfd95d` | — |
| `tests/90-jdwp-remote.tests.ps1` | 154 | `c9892c88e9e4` | — |
| `tests/CMakeLists.txt` | 3 | `f1727e1a8285` | — |
| `tests/evaluate-performance-budgets.ps1` | 72 | `533e6cf75963` | — |
| `tests/java/poc/clickgui/hook/GlFaultProbe.java` | 65 | `78af54e1f249` | — |
| `tests/java/poc/clickgui/hook/InteractiveStage1.java` | 93 | `47b111e60d87` | poc.provision.HostInfo, poc.provision.Json, poc.provision.ProvisioningException, poc.provision.SecureBootstrapLoader |
| `tests/java/poc/provision/CtStagingFaultFixture.java` | 92 | `e80898e03a2a` | com.sun.net.httpserver.HttpExchange, com.sun.net.httpserver.HttpServer |
| `tests/java/poc/provision/CtStagingFaultTest.java` | 64 | `3cb9e2f3fcb8` | — |
| `tests/java/poc/provision/LoaderLifecyclePayload.java` | 26 | `fbcbf7eac94c` | poc.clickgui.render.RenderContext, poc.clickgui.runtime.DemoRuntime |
| `tests/java/poc/provision/RemoteStagedDemoTest.java` | 66 | `1e23162c5606` | — |
| `tests/java/poc/provision/StagedLoaderTest.java` | 385 | `a3a19457ced9` | com.sun.net.httpserver.Filter, com.sun.net.httpserver.HttpExchange, poc.clickgui.runtime.DemoRuntime, poc.provision.testbackend.TestBackend |
| `tests/java/poc/provision/StagingLoadProbe.java` | 418 | `d5938d23c62c` | — |
| `tests/java/poc/qa/IdleFpsScenario.java` | 231 | `da01a38f321c` | com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason, org.lwjgl.sdl.SDLEvents, org.lwjgl.sdl.SDLKeycode, org.lwjgl.sdl.SDLMouse, org.lwjgl.sdl.SDLScancode, org.lwjgl.sdl.SDLVideo, org.lwjgl.sdl.SDL_Event |
| `tests/java/poc/qa/MinecraftFrameAgent.java` | 70 | `35f9fa3c70c9` | — |
| `tests/java/poc/qa/MinecraftQaProbe.java` | 118 | `ecbaaad16e66` | — |
| `tests/lib.ps1` | 101 | `c6939f01f1d9` | — |
| `tests/native/selftest.cpp` | 52 | `7ed32ca1715e` | — |
| `tests/review-staged-candidate.ps1` | 76 | `908d3ea58083` | — |
| `tests/run-minecraft-qa.ps1` | 356 | `c10d02e2a388` | — |
| `tests/summarize-minecraft-qa.ps1` | 80 | `bf511a742e73` | — |
| `tests/summarize-soak.ps1` | 66 | `63639d8b73da` | — |
| `tests/test-ct600-faults.ps1` | 123 | `5518263ce39f` | — |
| `tests/test-ct600-limits.ps1` | 236 | `b7f91e8f7312` | — |
| `tests/test-ct600-session.ps1` | 95 | `a7863fc0fecc` | — |
| `tests/test-staged-renewal.ps1` | 179 | `ff093899b11f` | — |
| `tests/test-staging-backend-local.ps1` | 147 | `c90f6684dd97` | — |
| `tests/verify-final-artifacts.ps1` | 57 | `c59089d991ac` | — |


## P00 planning review record

1. **Technical correctness.** Validated 188 expanded migration references and compared 311 file fingerprints across the two source snapshots. Spot-checked retained CTest, provisioning, overload, input and benchmark records. Verified all local Markdown links and relevant heading anchors. Corrected the current native GUI-scale timing and documented the legacy versus final staged provisioning discrepancy and the native dependency graph's shared core.
2. **Security and reliability.** Reconciled the canonical argument and research gate verdicts with the architecture, threat model, service design and owner register. Verified the F-01 charge ordering in source. Reviewed exact-file launch, role/version continuity, callback quiescence, no-secret packaging and authorization checks. Added an uninterrupted single-owner lease through standalone startup, retained-snapshot refresh and revocation-safe recovery requirements. P2 must demonstrate Windows launch binding. Stage 0, real-game approval and production gates stay blocked.
3. **Execution readiness.** Matched 29 uniquely owned work packages to 15 session prompts and 16 objective test gates. Checked allowed edit paths, parallel seams, prerequisite order and owner actions. S00 is the starting point. All product implementation and QA remain prospective.

These checks cover planning and historical evidence only. No reference tests were rerun and no product implementation was created.
