# S09 · S00 contract steward and CI consumer review

**Disposition** · PASS for internal consistency of this review-only proposal within the S00 contract-steward and CI-consumer scope. This is not approval to activate the policy, change a contract, cut over a provider, promote an artifact, or distribute a release. No blocking inconsistency was found in the reviewed proposal. Adoption remains BLOCKED pending all required consumer and S12 reviews, a steward-owned contract amendment with reviewed fixtures/tests, and separately qualified implementation and candidate gates.

| Record | Value |
| --- | --- |
| Role | S00 contract steward; CI consumer scope reviewed |
| Session ID | `01a235f5-aef9-75d3-8490-95f060d9f7d3` |
| Collaboration task | `/root/luna_s00_steward` |
| Reviewed branch | `codex/s09-strict-ed25519` |
| Exact reviewed SHA | `0010f3083a253789f84210bc08d7a067c53ea16d` |
| Review worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\s09-s00-steward-review` |
| Scope | `docs/development/proposals/STRICT_ED25519_RELEASE_POLICY_PROPOSAL.md`, proposed ADR-005 clause, renewal/channel-identity migration language, frozen Artifact/evidence/compatibility contracts and fixtures, relevant Go release tests/dependencies, and `.github/workflows/ci.yml` gate wiring |

## Findings

1. **Frozen data contracts and compatibility.** The proposal introduces verifier policy only: it adds no JSON fields, schema version, role, ABI, transport, or target-selection behavior. The v1 target-custom and assignment-target-custom schemas remain unchanged. The assignment descriptor's existing `signedRole` version and exact assignment/target bindings remain intact. The verifier's persisted channel-role metadata identity (version, digest, length), assignment companion identity, applicability expiry, artifact identity, and promotion ordinal stay bound together. Existing v1 schema/evidence fixtures do not encode TUF signatures or role-key encodings, so the Ed25519 rule does not make those data goldens incompatible. Contract goldens and tests must still be updated or supplemented as part of adoption to exercise the new signature policy, per the contract change process.

2. **Freshness versus channel identity.** At the current ordinal, only timestamp, snapshot, and top-level targets freshness metadata may advance; the exact authenticated delegated channel-role identity, artifact, assignment companion, and applicability expiry remain fixed. A channel-role re-sign/replacement that changes authenticated identity is an assignment change even if payload and runtime bytes are identical, so it requires an authorized higher promotion ordinal, higher delegated-role version, and new signed assignment. This matches the frozen companion contract and `CheckAssignmentRenewal`/release-state floor behavior. The rule preserves accepted role, ordinal, applicability, time, and target floors; no state reset, floor lowering, skipped root version, or implicit fallback is allowed.

3. **Strict Ed25519 policy.** Canonical non-identity prime-order public keys, canonical non-identity prime-order signature R points, canonical S scalars, and distinct-key threshold counting are a stricter verification acceptance rule, not a wire-format change. The proposal correctly retains TUF canonical signed bytes, role authorization/threshold checks, exact target digest and length, expiry, root rotation, and assignment validation. Root transitions remain consecutive and must satisfy old and new root thresholds. This review does not qualify crypto-provider correctness or establish that any current/standby/successor signer or inventory passes preflight.

4. **CI consumer and dependency graph.** `.github/workflows/ci.yml` runs `go vet ./...` and `go test -count=1 ./...` for each checked-in Go module on Windows and Ubuntu; the root module includes `release/policy/tuf` and the strict-vector/security and contract test packages. The existing pinned dependencies are `filippo.io/edwards25519 v1.2.0` and `github.com/theupdateframework/go-tuf/v2 v2.6.0`, with sums in root `go.sum`. The foundation module allowlist covers the root module, and `build/ci/foundation/policy.json` classifies `release/policy/` under the release-policy layer with only the frozen data-contract dependency. Its external module allowlist already includes `filippo.io/edwards25519`. No dependency or graph exception is required for this proposal.

5. **Gate scope.** The workflow's `ci-gate` requires all six jobs. Its Q01 subset is `windows-native`, both Go matrix jobs, and Linux C header jobs. Its Q12 subset is `windows-native`, dependency graph, forbidden paths, and secret scan. That is the existing foundation/PR-main gate; it does not by itself prove an exact release candidate, execute native Ed25519 differential comparison, qualify a native TUF provider, or verify an authorized live inventory. Those remain separate gates. The proposal and S09 handoff correctly leave exact-candidate Q01/Q12 and authorized inventory preflight open. A passing local source test or green source CI must not be reported as candidate/release acceptance.

## Tests and evidence

- **PASS** — Existing focused Go release and contract packages on the reviewed SHA, using pinned Go 1.27.4 with `GOWORK=off` and `GOFLAGS=-mod=readonly`:
  `go test -count=1 ./release/policy/tuf ./release/policy ./tests/security/release/tuf ./tests/security/release ./tests/contract/artifact ./tests/contract/compatibility`
- **PASS** — Pinned Go executable identity: `go1.27.4 windows/amd64`; SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`, matching `build/toolchains/toolchain-lock.json`.
- **PASS** — The focused security test includes the checked-in 955-row Ed25519 admission corpus and enforces its recorded digest and row count.
- **NOT_RUN** — 955-row Go/native comparator; no comparator executable was supplied to this review run.
- **NOT_RUN** — 27-case native TUF differential corpus; the repository records Go-oracle-only results because no qualifying native TUF provider is selected.
- **NOT_RUN** — GitHub workflow run on this SHA and exact-candidate Q01/Q12; this review did not build or qualify a release candidate. Proposal adoption/candidate acceptance remains **BLOCKED** until required evidence and approvals exist.

## Scope and next action

This review covers only the S00 contract steward and CI consumer concerns listed above. CI consumer review does not substitute for the S05 verifier/provider, S11 operations, or S12 independent reviews. Keep the proposal inactive until those reviews are recorded, any disagreement is resolved, and the steward processes the contract/ADR amendment with golden and contract-test changes. Native provider qualification, signer and inventory preflight, exact-candidate evidence, and all production/Minecraft approvals remain separate. No production, Minecraft, or reference-repository actions were performed.
