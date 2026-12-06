# Blocker and defect campaign

**Owner decision · 2026-12-05.** Work concentrates on removing the ten problems of the 2026-12-05 status report. The OD-01 first-trust problem stays deferred as recorded in the [README](../README.md); no further bootstrap research. The open security finding and all distribution gates remain. Luna and Haiku implement independent packages in parallel; Sol reviews. No general audits, no re-running unchanged passed tests outside integration boundaries, no new features, no unapproved hooks, no gate bypass and no PASS without evidence. A repeated REWORK is answered with a root-cause analysis, not another identical fix round. Finished corrections go into the shared integration candidate promptly. Local host blocks are reported separately from product defects.

Listed in the owner's priority order. "Candidate" is `codex/integration-trial-s05-s08`.

| # | Problem | Priority | Status | Responsible | Next step |
| --- | --- | --- | --- | --- | --- |
| 3 | Go helper lacks CFG/CET; CI red | 1 | **FAIL**: the helper CFG/CET gate remains open. Test-only helper-side lifecycle component is integrated at `3b16e77`; its exact-commit native CTest is **PASS (6/6)** and independent Sol review is **REVIEWED_PASS**. The Python fixture correction at `3f57048` passed hosted `python-tests` in exact-SHA [run #102](https://github.com/m4teaaja/Motchi/actions/runs/47689079617); all Go, C-header, dependency, forbidden-path and secret-scan jobs passed. Windows-native failed **99/100 CTests**, solely `foundation_pe_hardening_ship`: `motchi_provisioner.exe: missing Control Flow Guard; CET shadow stack compat`. The candidate remains blocked by the known helper gate. | Codex; Sol reviews | Keep the shipping gate FAIL pending a qualified helper architecture and separately approved cutover |
| 4 | Native trust-state durability; MOT-004 budget | 2 | **OPEN / BLOCKED**: ordinary startup load in candidate; durability unqualified; the approved MOT-004 target is not enforced. The isolated measurement attempt at `6f942dc` records **BLOCKED / NOT_RUN**: workstation is not the declared minimum host and pinned MSVC/CMake/Ninja were unavailable, so no native verifier was built or measured. | S05 | Run the complete boundary matrix on the declared minimum host, obtain independent review, then continue TUF role-expiry validation during load |
| 8 | DS-08 crash coverage | 2 | **PARTIAL / BLOCKED**: candidate has 10 local restart cases after killed and refused publications with Sol sign-off. The separate `codex/campaign-ds08-hosted-test` branch at `1de44d8` registers the test and adds an exact-toolchain hosted lane; code SHA `85a3431` is **REVIEWED_PASS**. Hosted run #103 failed closed because `windows-latest` does not match the pinned MSVC/CMake/Ninja toolchain, so the DS-08 configure/build/CTest steps are **NOT_RUN**. This environment block is not a test failure. No package integration. Marker/record refusal, power loss and symlink/owner fixtures remain open or BLOCKED. | Lead | Provide the exact locked toolchain on a qualified hosted runner, then run the registered test; continue the remaining fixtures |
| 6 | CE-10: release of a UI-consumed key could reach the host | 3 | **CLOSED**: in candidate, Sol sign-off, hosted CI run 90 Windows job 96 of 97 (only the CFG/CET test failed) | Lead | none |
| 7 | S13-B host event gate | 3 | **CLOSED** for synthetic scope: narrowed gate in candidate, Sol sign-off, `host_gate` PASS in hosted CI run 92; no game host uses it yet | Lead | none |
| 9 | D3D12 device removal (R-S02-1) | 4 | **INTEGRATED TEST-ONLY; TARGET TESTS PASS; HOSTED JOB FAIL**: `codex/s02-device-removal` at `b4a3844` corrects the reviewed proposal and is integrated into the candidate. Registered WARP stress and sampler fail-closed regression passed locally (2/2) and in hosted run #104 (tests #105 and #107; 28.91 s and 0.05 s). Independent Sol review passed the exact commit. The Windows-native job remains **FAIL** because `foundation_pe_hardening_ship` reports the known provisioner CFG/CET failure; the overall CI gate remains red. No runtime/product code changed. | S02; Sol review | Preserve the test-only scope; keep the known CFG/CET shipping gate FAIL until a qualified helper and separately approved cutover |
| 5 | BLD-01: reproducible builds | 5 | **Exact-source local build and MSVC symbol archive qualification PASS; hosted/second-machine/Q12/Q13 NOT_RUN; release BLOCKED**: fresh STRICT Release build from candidate `7c226d40` produced the full 15-file ship inventory. Both MSVC EXE/PDB pairs passed independent DbgHelp identity checks and archive/hash/content validation; six refusal cases passed. Packaging: 84 PASS, 2 host-capability/privilege fixtures BLOCKED. Full shipping PE gate remains **FAIL** solely for the Go helper CFG/CET finding. Local evidence is independently **REVIEWED_PASS** in S11 handoff; hosted CI remains billing-blocked. | S11; independent review | Restore billing and provide an exact-lock runner; obtain second-machine reproducibility plus full Q12/Q13 evidence; keep release use blocked |
| 10 | Test debt | 6 | **MOSTLY CLOSED; S04 STEWARD ACCEPTED, INTEGRATION PENDING**: exact proposed commit `ad2a587eadeeabb2db067e527092cea8ff0f43dc` adds only synthetic `WM_CAPTURECHANGED` coverage to S04-owned `tests/integration/host/session.cpp`. Focused Windows test **PASS (1/1)**, independent exact-commit review **REVIEWED_PASS**, S04 Contract Steward **ACCEPT**. The test remains outside the candidate until normal exact-head CI and integration gates can run. | Lead; S04 Contract Steward | Preserve the S04 acceptance; integrate only after exact-head CI becomes available and passes |
| 1 | OD-01 trusted first start | deferred | **BLOCKED**, deferred by owner | Owner | Revisit before wider distribution |
| 2 | Minecraft host interface | owner | **SPEC DRAFT REVIEWED** (H2); no hook approved | Owner reads; steward decides window destruction while quarantined | [H2 specification](development/proposals/MINECRAFT_H2_INTERFACE_SPEC.md); next a synthetic harness under `tests/` once the owner accepts the draft |

Priority 7 of the decision (full integration and acceptance of the corrected components) follows once items 3, 4 and 7 are in the candidate.

## Go helper CFG/CET root cause · 2026-12-06

The exact shipping target is produced by a custom pinned Go 1.27.4 build with `CGO_ENABLED=0` and the internal linker. The native CMake `/guard:cf` and `/CETCOMPAT` settings do not reach this command. CFG needs compiler-inserted indirect-call checks as well as linker metadata; relabeling the PE or using an external linker cannot add checks to already compiled Go calls. A CET compatibility mark alone is not runtime compatibility evidence. No safe flag-only fix was identified. Keep the helper gate **FAIL** and do not cut over the test-only native verifier/helper. Closure requires a supported compiler/runtime path with qualified CFG and CET behavior, exact-package gates, independent review and a separately approved cutover. The scoped feasibility review made no source changes or builds.

## S11 symbol archive namespace race · 2026-12-06

The S11 package was integrated from `codex/s11-symbol-archive-tool`. Its exact
Windows/NTFS publication fix is `ac65c5222e18ed7f0d33230310a1ef78312735f3`;
test-selection follow-up `1f5b6bbc733c8edb178ecda9d55722733adb80a` confines
end-to-end publication tests to Windows while retaining portable parser,
validation and directory-identity tests. Independent review is
**REVIEWED_PASS** for the scoped namespace race. On Windows 11 build 26100,
Python 3.15.2 and fixed NTFS C:, focused tests passed 12/12 and the full
packaging suite passed 86 with 2 existing environment-dependent skips. The
adversarial cases show the output ancestor and staging file resist rename, and
a destination collision is preserved without a temporary file. Exact-candidate hosted CI is **BLOCKED / NOT_RUN**: hosted run #106 on `3467bb1` never started any job because GitHub reported failed account payments or a spending-limit restriction. This is an external runner block, not a product test failure. Rerun after the account limit is resolved. Real pinned MSVC PDB
compatibility, second-machine comparison and hosted reproducible-build proof
remain **NOT_RUN**. No release archive was created; release qualification,
storage policy, retention and access policy remain open under ADR-005.

## S11 exact-source MSVC symbol qualification · 2026-12-06

Fresh isolated STRICT Release build at exact source `7c226d40ef7c32d90758da5aeab26a8534c6d8a5` produced the full 15-file shipping tree and two local QA symbol archives. Their hashes are `a5667c22346bd21a84bd7dfd9210eefe30ef5590c8bf3c03c9c190f767fe25f2` (standalone) and `8ad193d6b9965f22a32c412886c6a825f75f498317ba1922c18f9265da2a235a` (startup). Both actual PE/PDB pairs passed DbgHelp identity checks; manifests, archive members, embedded PDB bytes and all 37 indexed evidence files were independently rehashed. The handoff is committed at `26080fbf182771914deff26c2fc1ffa910102f3f` after independent **REVIEWED_PASS** of source commit `4c8401f1b83641016af96619724af12bce0cc720`. These are restricted local QA outputs, not release artifacts. Candidate hosted CI, second-machine reproducibility, full Q12/Q13 and release qualification remain **NOT_RUN / BLOCKED**.

## Campaign #10 desktop capture-loss regression · 2026-12-06

Proposed cross-owner test change: `codex/campaign-host-capture-loss-test`, start `af34d4a2970726b31d4a4815acc36ff5212491d5`, commit `ad2a587eadeeabb2db067e527092cea8ff0f43dc`. It adds only a synthetic `WM_CAPTURECHANGED` regression in `tests/integration/host/session.cpp`; focused pinned Windows/MSVC `integration_host.review-window` is **PASS (1/1)** and independent exact-commit review is **REVIEWED_PASS**. No product or contract code changed. Per the S04 ownership boundary, this is a proposed diff awaiting the S04 owner’s disposition; it has not been integrated or pushed. Hosted CI and non-Windows behavior remain **NOT_RUN**.

## Campaign #8 DS-08 hosted coverage · 2026-12-06

The separate package branch `codex/campaign-ds08-hosted-test` ends at `1de44d84b275457db2210545b2e5e65c36640669`; code and workflow changes at `85a34310cc8736157c62102124dc20052b22073d` are **REVIEWED_PASS**. It registers `native_tuf_transaction_test` with CTest and adds an isolated hosted configure/build/test lane after a fail-closed exact-toolchain preflight. Hosted [run #103](https://github.com/m4teaaja/Motchi/actions/runs/47694499924) executed the preflight on `windows-latest`, which reported CMake 4.5.0 vs locked 3.31.6-msvc6, Ninja 1.13.2 vs 1.12.1, MSVC 19.52 vs 19.44, linker 14.52 vs 14.44, VS 18.12 vs 17.14, and toolset 14.52 vs 14.44. The DS-08 configure/build/CTest steps were skipped. Classify host **BLOCKED**, DS-08 hosted test **NOT_RUN**; this is not a product test failure. Keep the package outside the candidate until an exact locked runner can execute the test and the assigned integration gates pass.

## Campaign #9 device-removal stress · 2026-12-06

The initial proposal on `codex/s02-device-removal` (parent `4147029c0791e6e5d9ef3fd642a32b6567d5d936`) received **REWORK** for placeholder leak bounds, ignored process-sampling failures, and nondeterministic surface/stop synchronization. The corrected test-only package at `b4a384495786140e3a1df4c99a90bbb9424c1f0b` was integrated into this candidate. Local registered WARP stress plus sampler-failure regression passed **2/2**; hosted run #104 passed exact CTests #105 (`integration_device_removal_stress.warp.device-removal-stress`, 28.91 s) and #107 (`process-sampler-fail-closed`, 0.05 s). Independent review is **REVIEWED_PASS**. Hosted run #104 passed the two exact-package cases (#105, 28.91 s; #107, 0.05 s). Candidate run #105 at `48f06e1` repeated both cases (#106, 26.32 s; #108, 0.03 s) as PASS. The Windows-native job and overall CI gate are **FAIL** only at the separately known `foundation_pe_hardening_ship` provisioner CFG/CET assertion. No runtime/product code changed.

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
