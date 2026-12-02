# S09–S11 independent release-operations consumer review

## Review identity and scope

| Field | Value |
| --- | --- |
| Session ID | `01a235fd-49db-7752-a05b-f78a6d6e2329` |
| Role | S11 release-operations consumer; independent of S09/S05/S11 implementation authors |
| Task | `/root/luna_s11_consumer` |
| Reviewed branch | `codex/s09-strict-ed25519` |
| Exact reviewed SHA | `0010f3083a253789f84210bc08d7a067c53ea16d` |
| Review work | Evidence and scoped tests only; no implementation, architecture, deployment, contract, signer or key changes |

## Independent disposition

**BLOCKED for strict-policy cutover, signed-inventory preflight, and release acceptance.** I concur with the proposed separation between same-ordinal top-level freshness renewal and a changed authenticated channel identity requiring a higher-ordinal signed assignment, subject to the findings below. This is a consumer review of policy and fixture behavior; it is not approval to activate strict Ed25519, promote a channel, or publish a candidate.

## Findings

1. **Strict signing-key and metadata migration preflight is specified but not demonstrated.** The proposal requires active, standby, and successor signer preflight and an exact metadata audit. No authorized signed inventory or public TUF graph was available for inspection, and no key identifiers or metadata bytes were available to qualify. The 955-row primitive comparison and 27-case Go-oracle corpus do not exercise a production migration or enable a provider cutover. Keep the existing trusted state and floors; do not reset or lower them. If existing signers cannot satisfy policy, the documented choices are independently authorized enrollment or a consecutive old/new threshold root rotation. Neither path is evidenced here.

2. **The two ordinal paths are partly covered, but the positive changed-channel transition remains unproven.** `TestSignedApplicabilityRollbackBeforeTargetRequest` and `TestApplicableStorePreflightPromotionAndMigration` show that same-ordinal freshness can advance while retaining the exact delegated role, target, assignment companion, and expiry, and that a changed channel role at the same ordinal is rejected without changing state or reaching launch. `TestSignedReplayRollbackAndForwardRenewal` covers exact-artifact freshness renewal and rollback. The state migration test covers a higher V1 ordinal followed by exact V2 attachment. I found no positive verifier test that changes authenticated channel identity, advances the channel role version and promotion ordinal, and accepts a newly signed assignment bound to the exact candidate. S05's requested combined promotion-authority and verifier proof therefore remains a gap.

3. **The authoring authority test is a fixture check, not owner-authentication evidence.** `TestAuthorRequiresOwnerGateForBetaAndStable` exercises only Beta and only rejection when the injected test gate returns `automation-dev`; despite its name, it does not exercise Stable or a positive owner-approved Beta/Stable assignment. The adjacent author test shows a synthetic Dev gate response. In production, the API trusts its injected `ApprovalGate`; authentic owner identity and exact-candidate authorization remain responsibilities of the integration that supplies that gate. The CLI is intentionally limited to local/test Dev. No Beta/Stable authority is approved by this review.

4. **Recovery coverage is local and does not qualify operational cutover.** The policy tests verify read-only schema-2-to-3 state migration and preservation of accepted floors, while the repository bootstrap fence permits exact-intent retry and rejects a different request. The prior S05 handoff records schema 1 as lacking authenticated role identities and therefore failing closed under schema 2. No live migration, interrupted release operation, or staging restore drill was performed. There is no evidence supporting reset, floor rollback, skipped root versions, or fallback recovery.

5. **Exact-candidate Q01/Q12 and signed-inventory preflight are unavailable.** No candidate-bound Q01/Q12 record, inventory index digest, independently enrolled root, or indexed signed metadata/target/assignment/evidence set was found in the reviewed worktree. The author fixture's Q01/Q12 rows are synthetic schema examples and do not authenticate a CI run or establish test results. `repository.Load` checks inventory structure and bytes but does not verify the TUF graph; the service's complete assignment/evidence binding is private to activation, which also mutates accepted state. The S09 handoff records that a read-only end-to-end service preflight is not exposed. Exact candidate provenance and preflight therefore remain **BLOCKED**; Q01/Q12 on a release candidate are **NOT_RUN**.

## Scoped test execution

All commands used the repository-pinned Go 1.27.4 toolchain with `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`, against the reviewed SHA. Results establish fixture behavior only.

| Command | Result |
| --- | --- |
| `go test -count=1 -timeout=90s -run 'TestAuthorRequiresOwnerGateForBetaAndStable|TestAuthorRejectsExpiredAndRollbackInputs|TestBootstrapFenceAllowsOnlyExactRecovery' ./release/repository/...` | **PASS** |
| `go test -count=1 -timeout=90s -run 'TestSignedReplayRollbackAndForwardRenewal|TestSignedApplicabilityRollbackBeforeTargetRequest|TestApplicableStorePreflightPromotionAndMigration|TestSignedApplicabilityRollbackBeforeTargetRequest' ./tests/security/release/tuf` | **PASS** |
| From `tests/integration/service`: `go test -count=1 -timeout=120s -run 'TestPinnedInventory|TestV2InventoryGoldenReplay|TestSignedInventoryActivationRollbackPreservesSnapshot' .` | **PASS** |

## Provenance and next gate

The reviewed tests and authoring are independently authored product-workspace code using disposable in-memory keys and synthetic artifacts. No source was copied or changed in this review. Before any strict-policy cutover, the S05/S09 preflight requirements still need actual authorized signer and inventory evidence, exact candidate provenance and Q01/Q12, plus the positive higher-ordinal changed-channel assignment proof combined with promotion-authority coverage. Preserve current state and rollback floors until those gates are independently reviewed.
