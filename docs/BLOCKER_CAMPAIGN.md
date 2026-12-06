# Blocker and defect campaign

**Owner decision · 2026-12-05.** Work concentrates on removing the ten problems of the 2026-12-05 status report. The OD-01 first-trust problem stays deferred as recorded in the [README](../README.md); no further bootstrap research. The open security finding and all distribution gates remain. Luna and Haiku implement independent packages in parallel; Sol reviews. No general audits, no re-running unchanged passed tests outside integration boundaries, no new features, no unapproved hooks, no gate bypass and no PASS without evidence. A repeated REWORK is answered with a root-cause analysis, not another identical fix round. Finished corrections go into the shared integration candidate promptly. Local host blocks are reported separately from product defects.

Listed in the owner's priority order. "Candidate" is `codex/integration-trial-s05-s08`.

| # | Problem | Priority | Status | Responsible | Next step |
| --- | --- | --- | --- | --- | --- |
| 3 | Go helper lacks CFG/CET; CI red | 1 | **FAIL**: the helper CFG/CET gate remains open. Test-only helper-side lifecycle component is integrated at `3b16e77`; its exact-commit native CTest is **PASS (6/6)** and independent Sol review is **REVIEWED_PASS**. The Python fixture correction at `3f57048` passed hosted `python-tests` in exact-SHA [run #102](https://github.com/m4teaaja/Motchi/actions/runs/47689079617); all Go, C-header, dependency, forbidden-path and secret-scan jobs passed. Windows-native failed **99/100 CTests**, solely `foundation_pe_hardening_ship`: `motchi_provisioner.exe: missing Control Flow Guard; CET shadow stack compat`. The candidate remains blocked by the known helper gate. | Codex; Sol reviews | Keep the shipping gate FAIL pending a qualified helper architecture and separately approved cutover |
| 4 | Native trust-state durability; MOT-004 budget | 2 | **OPEN / BLOCKED**: ordinary startup load in candidate; durability unqualified; the approved MOT-004 target is not enforced. The isolated measurement attempt at `6f942dc` records **BLOCKED / NOT_RUN**: workstation is not the declared minimum host and pinned MSVC/CMake/Ninja were unavailable, so no native verifier was built or measured. | S05 | Run the complete boundary matrix on the declared minimum host, obtain independent review, then continue TUF role-expiry validation during load |
| 8 | DS-08 crash coverage | 2 | **PARTIAL**: restart after killed and refused publications in candidate (10 cases, Sol sign-off, local). Marker/record refusal, power loss and symlink/owner fixtures open or BLOCKED | Lead | Confirm in hosted CI; remaining cases need a qualified host |
| 6 | CE-10: release of a UI-consumed key could reach the host | 3 | **CLOSED**: in candidate, Sol sign-off, hosted CI run 90 Windows job 96 of 97 (only the CFG/CET test failed) | Lead | none |
| 7 | S13-B host event gate | 3 | **CLOSED** for synthetic scope: narrowed gate in candidate, Sol sign-off, `host_gate` PASS in hosted CI run 92; no game host uses it yet | Lead | none |
| 9 | D3D12 device removal (R-S02-1) | 4 | **IN WORK** | Haiku | Repeated device-removal stress test |
| 5 | BLD-01: reproducible builds | 5 | **PASS on one workstation**: PDBs exempted by owner (ADR-005); two clean builds give identical distribution trees; 73-byte difference explained (relink over an old PDB). Second machine and hosted comparison NOT_RUN. Isolated symbol-archive branch `codex/s11-symbol-archive-tool` at `4c91331` has local parser tests (10/10) and the packaging suite (84 PASS, 2 skipped); independent review accepts the RSDS parser correction, but publication remains **BLOCKED** by a Windows destination-namespace race. It is not integrated or usable for release artifacts. Real MSVC PDB compatibility and hosted CI NOT_RUN. | S11 | Resolve and independently test handle-bound Windows publication; then verify with a real pinned MSVC PDB and exact CI; second-machine comparison |
| 10 | Test debt | 6 | **MOSTLY CLOSED**: exit-window regression and smoke folders in candidate. One remaining desktop-host capture-loss path now has a focused proposed regression on `codex/campaign-host-capture-loss-test` at `ad2a587`; focused Windows test **PASS (1/1)** and independent review **REVIEWED_PASS**. The change remains outside the candidate pending S04 owning-session disposition. | Lead | S04 owner to integrate the proposed test or return specific rework; hosted exact-SHA CI remains unverified |
| 1 | OD-01 trusted first start | deferred | **BLOCKED**, deferred by owner | Owner | Revisit before wider distribution |
| 2 | Minecraft host interface | owner | **SPEC DRAFT REVIEWED** (H2); no hook approved | Owner reads; steward decides window destruction while quarantined | [H2 specification](development/proposals/MINECRAFT_H2_INTERFACE_SPEC.md); next a synthetic harness under `tests/` once the owner accepts the draft |

Priority 7 of the decision (full integration and acceptance of the corrected components) follows once items 3, 4 and 7 are in the candidate.

## Go helper CFG/CET root cause · 2026-12-06

The exact shipping target is produced by a custom pinned Go 1.27.4 build with `CGO_ENABLED=0` and the internal linker. The native CMake `/guard:cf` and `/CETCOMPAT` settings do not reach this command. CFG needs compiler-inserted indirect-call checks as well as linker metadata; relabeling the PE or using an external linker cannot add checks to already compiled Go calls. A CET compatibility mark alone is not runtime compatibility evidence. No safe flag-only fix was identified. Keep the helper gate **FAIL** and do not cut over the test-only native verifier/helper. Closure requires a supported compiler/runtime path with qualified CFG and CET behavior, exact-package gates, independent review and a separately approved cutover. The scoped feasibility review made no source changes or builds.

## S11 symbol archive implementation checkpoint · 2026-12-06

The isolated S11 branch `codex/s11-symbol-archive-tool` starts at candidate `3f57048` and currently ends at `4c9133183e4e6b034b359fdad920276056df0d09`. Its RSDS parser correction is **REVIEWED_PASS**; targeted tests pass 10/10 and the packaging suite passes 84 with 2 filesystem skips. The full tool remains **BLOCKED** because output publication re-resolves a replaceable destination path after checking that it is outside the shipping tree. Independent review requires handle-bound Windows namespace identity through publication and adversarial path-swap regressions. The branch handoff forbids integration or release use while this is open. It also records real MSVC PDB compatibility and exact hosted CI as **NOT_RUN**. Storage, retention and access policy remain open under ADR-005.

## Campaign #10 desktop capture-loss regression · 2026-12-06

Proposed cross-owner test change: `codex/campaign-host-capture-loss-test`, start `af34d4a2970726b31d4a4815acc36ff5212491d5`, commit `ad2a587eadeeabb2db067e527092cea8ff0f43dc`. It adds only a synthetic `WM_CAPTURECHANGED` regression in `tests/integration/host/session.cpp`; focused pinned Windows/MSVC `integration_host.review-window` is **PASS (1/1)** and independent exact-commit review is **REVIEWED_PASS**. No product or contract code changed. Per the S04 ownership boundary, this is a proposed diff awaiting the S04 owner’s disposition; it has not been integrated or pushed. Hosted CI and non-Windows behavior remain **NOT_RUN**.

## S13-B root cause and narrowed design

Repeated REWORK had three causes: the gate duplicated deferral that `Session` already does and synthesized surface facts to replay a loss; one stated rule contradicted CE-10 (a release after close must stay consumed) and one could not be enforced (the standalone host uses `Session` directly by design); and the contract of `wakeDispatch` was never stated. Narrowed design:

1. The gate is the only entry for a game host and forwards `input` and `cancel` always. It does not try to hide the public `Session` type.
2. Busy means an open blocking scope or a `Session` call made by the gate.
3. A surface fact that arrives while busy is validated and only the newest is kept. If it shows lost focus, lost visibility or minimized, the gate calls `Session::cancel()` at once. No synthetic facts and no delivery budget. A `0x0` framebuffer means unknown, not lost.
4. When the gate becomes idle: execute a latched close, otherwise deliver the newest surface once, then always pump. Facts that arrive during that delivery are delivered after a posted wake. `wakeDispatch` must post and never run synchronously.
5. Frames are dropped while busy, while a close is latched or while a surface is pending.
6. Teardown is permitted only when the lifetime has started, `Session` reports stopped and no gate or `Session` call is on the stack.
7. Retained input pairing belongs to `Session` and follows CE-10, also after close.

## Native Pipe V2 lifecycle: root cause of the repeated REWORK · 2026-12-05

The lifecycle was written entirely inside the disposable test fixture. The tests therefore checked test code, and properties such as cleanup before `CANCELLED`, offer expiry and rejection before a payload read were the fixture's claims about itself. Further assertion patches would not move the native helper forward. Decision (lead): the fixture branch is not merged; next the state machine moves into a helper-side component with an injected clock and backend, and the fixture supplies only the backend. The shipped provisioner keeps its current behaviour.
