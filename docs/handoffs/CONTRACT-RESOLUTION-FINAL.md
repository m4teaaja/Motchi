# Contract Resolution — Final Handoff

Date: 2026-12-07 (Europe/Berlin)

## Checkpoint and usage

- Candidate: `codex/integration-trial-s05-s08` at `a14ce71408755bd7f6afea56ef22f52109d0e9e9`.
- Local tracking ref observed: `origin/codex/integration-trial-s05-s08` at `7c226d40ef7c32d90758da5aeab26a8534c6d8a5`; candidate is 41 commits ahead of this local ref. No fresh remote comparison was made.
- Candidate worktree: `C:\Users\mateaaja\Documents\Motchi-worktrees\integration-trial-s05-s08`; preexisting untracked `tests/security/packaging/__pycache__/` preserved.
- Separate S09: `codex/s09-native-composed-parity` at `75d97bcbd5e53faf2bdefb0e031fd1d962fe5b57`; local worktree clean; no local `origin/codex/s09-native-composed-parity` ref.
- Verified candidate bundle retained: `C:\Users\mateaaja\Documents\Motchi-checkpoints\native-provider-a14ce71-eee1c76659d24d27988c6d8dd2167400\codex-integration-trial-s05-s08.bundle`; SHA-256 `7e7e30bdcfab8936ce0b571f7c281945c7279a58a8428e89febdb3b6a1a85bd7` (3,177,457 bytes). Prior restore check recovered exact candidate.
- Verified S09 bundle retained: `C:\Users\mateaaja\Documents\Motchi-checkpoints\s09-native-composed-75d97bc-20261207\codex-s09-native-composed-parity.bundle`; SHA-256 `04a8a5c5848fa8cae9845d330c98ce6030f5e66b0a76baaa6633772fb7152bf8` (1,778,619 bytes). Prior restore check recovered exact SHA and `git fsck --full` passed.
- Latest usage read: 7% used / 93% remaining in five-hour window; weekly 91% used / 9% remaining; no credits. Remaining weekly capacity was reserved for review and handoff, not a new implementation.

## Formal dispositions

| Owner / role | Disposition | Scope and remaining boundary |
| --- | --- | --- |
| S00 Contract Steward | **ACCEPTED**: error priority Root before Environment (same `STATE_BINDING` category); same-lock fresh Read-Modify-Publish; lock lifetime through reopen/final clock checks (2-second transaction deadline); permitted V1 transitions; `SUCCESS` requirements. **PENDING**: suffix meaning/profile binding; cross-channel expiry; exact clock sample count/placement. | This is normative contract semantics only. Provider/consumer/S12 review and implementation qualification remain separate. No contract/schema file changed. |
| S09 Provider | **Partial position recorded**. Agrees with current suffix syntax, channel-key/floor semantics, phased error categories, full transaction under one OS lock, and qualified-durability `SUCCESS`. | Suffix-to-artifact/profile binding, cross-channel applicability expiry, and exact clock source/sample mapping remain PENDING with consumers/S12. Writer and verifier→state→store transaction are not implemented. |
| S05 Consumer | **ACCEPTED** for contract semantics 4–8; **PENDING** for suffix, other-channel expiry, and time sampling. `verification_test.go`: **ACCEPTED** as a scoped verifier fixture. `native_binding_parity_test.go`: **REWORK** because native comparisons silently disappear when `MOTCHI_NATIVE_VERIFIER_TEST_EXE` is unset. | S05 requested explicit skipped/oracle-only status and that parity acceptance require native mode. No changes made. |
| S06 Consumer / Offer-Custody | **PENDING / not represented** in received dispositions. | Required for suffix/profile, cross-channel behavior, time/offer semantics, and HTTP adapter ownership. |
| S12 Independent Security Review | **REWORK** for current Trust-State schema/code gaps; persistent provider qualification **BLOCKED**. HTTP test-boundary definition after security corrections: **REVIEWED_PASS**, definition only. | S12 review is not steward or consumer acceptance and does not authorize implementation/cutover. S06 adapter and S07 fixture owner/consumer approvals remain pending for HTTP. |

## Concrete findings and unfinished regressions

1. V1 suffix mismatch: prose and Go accept a target suffix ending in `-`; JSON Schema and native codec reject it. Separately decide opaque suffix vs artifact-kind/profile binding before resolving.
2. Cross-channel mismatch: native Store Load rejects on any expired channel applicability; semantics for a requested channel vs another channel remain pending.
3. Root/Environment error ordering: S00 contract says bind marker root anchor, then compare environment, then validate root chain. Native codec currently checks historical roots first and can report `STATE_CORRUPT` instead of `STATE_BINDING` for a combined mismatch. S12 found no demonstrated auth bypass; exact error-contract regression is needed.
4. Time samples: load model tests use fixed clocks; fresh samples and ordering through a future writer remain unspecified/unqualified.
5. Persistent mutation remains absent: no typed same-lock writer composing verifier result → V1 state transition → transactional store → exact reload/fail-closed. No qualified persistent `SUCCESS`.
6. S09 parser parity: S12 found a signed-input parser parity gap: native time validation checks hour/minute/second upper bounds but not negative values, while Go rejects invalid RFC3339 fields. Confirm with a signed Go/C++ regression before changing code; no bypass is claimed.
7. Signed differential vectors still missing for (a) rejection after successful root rotation and (b) missing assignment `custom`. S09 rotation assertion is in-memory only, not a signed Go/C++ vector.
8. S05 parity test REWORK: unset `MOTCHI_NATIVE_VERIFIER_TEST_EXE` must not produce an apparently passing native-parity result.

## HTTP-V2 test boundary

S09 proposed S06-owned isolated test adapter, S07-owned loopback service fixture, S09 composition, S00 steward for shared-contract changes, and S12 review. S12 initially returned REWORK; the amended definition was **REVIEWED_PASS** as a boundary only:

- Adapter accepts a per-test injected canonical HTTPS origin at literal `127.0.0.1` and an explicit allowlist of existing HTTP-V2 paths. Reject any other origin/path before sending proof or token bytes.
- Explicitly disable system/environment proxies. Fixture binds only `127.0.0.1` on a random port.
- Use ephemeral per-test CA and matching IP SAN `127.0.0.1`; enforce normal chain, hostname, validity, and EKU checks in scoped adapter configuration. No system truststore changes, callback bypass, or disabled validation.
- Never follow 3xx; regress off-loopback, disallowed path, proxy, TLS-negative, and redirect credential-leak cases.
- Use synthetic identities/data, bounded contract-defined deadlines/body limits, and isolated disposable roots. No product/helper/shipping linkage, production endpoints, real credentials, or trust-model changes.
- Existing release GETs under V2 Bearer remain governed by their existing V1 routes; the HTTP-V2 path allowlist does not authorize them by implication.

S12: **REVIEWED_PASS for definition only**. S06/S07 owner and consumer review must confirm the seams/paths before implementation. No contract addition is currently authorized; if a gap is found, route it through S00/provider/consumer review first.

## Evidence and gates

- V1 contract blob in candidate: `903caad00651faf6a11fa794c7d8954e6e44cd2b`.
- Core references: `contracts/artifact/standalone-qa-trust-state-v1.md`; `contracts/artifact/standalone-qa-trust-state-v1.schema.json`; `docs/handoffs/NATIVE_PROVIDER_PARITY.md`; `docs/handoffs/NATIVE-TRUSTSTATE-STORE-LOAD-COMPOSITION.md`; native `tests/security/standalone/native_tuf/{codec,store}`.
- Earlier independent S12 record: `C:\Users\mateaaja\Documents\Motchi-worktrees\s09-native-tuf-independent-review\docs\quality\runs\standalone\S09-S12-NATIVE-TUF-INDEPENDENT-QUALIFICATION.md`, commit `cf4a1be8981db4e8e7ef7da4241db8624d6432cf` on its separate review branch. This turn's Trust-State and HTTP boundary dispositions were thread reviews; no new evidence report was committed.
- No product code edits, builds, measurements, pushes, merges, or Hosted-CI attempts were performed. During the S12 review, the existing pinned Go contract model test ran once and passed (`GOTOOLCHAIN=local GOFLAGS=-mod=readonly GOWORK=off; go test -count=1 ./tests/contract/native_state`); it was not repeated after S00's final disposition.
- Namespace/crash/power-loss durability and reparse/symlink host qualification remain **NOT_RUN/BLOCKED**; CET runtime remains **BLOCKED**; shipping Go CFG/CET gate remains **FAIL**; Hosted-CI billing blocker unchanged. No MOT-004 rerun.
- Protected legacy HTTP-V2 QA root untouched. No secrets or sensitive QA artifacts copied.

## Resume order

1. Obtain S06 consumer disposition for Trust-State points 1–3 and S05/S06/S09 consumer alignment on channel/time semantics; let S12 review the resolved text. S00 then records the resulting final contract disposition. Do not write a persistent transition before that.
2. Resolve S12 code/schema REWORKs: suffix/schema/codec agreement after decision; cross-channel expiry behavior after decision; Root/Environment error-order regression; signed RFC3339 parser differential.
3. Repair `native_binding_parity_test.go` so oracle-only execution cannot be mistaken for native parity; add signed Go/C++ cases for post-root-rotation rejection and missing assignment `custom`; obtain S05 acceptance and independent exact-SHA review.
4. With contract and owners accepted, implement the smallest typed same-lock verifier→state→store transaction using existing components; negative verifier results must leave persisted state unchanged. Qualify durability separately; do not claim `SUCCESS` until host evidence meets the contract.
5. Before any HTTP adapter implementation, obtain S06/S07 owner/consumer acceptance of the S12-reviewed boundary; then use a separate test-only target and exact existing wire contracts.
6. Preserve both bundles and this local handoff. No push, main merge, Hosted-CI run, provider cutover, release approval, or gate bypass.




