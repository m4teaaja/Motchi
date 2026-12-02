# Proposed strict Ed25519 release-policy amendment

**Disposition** · Review-only proposal, 2026-12-02. The owner approved this proposal in principle; this is not approval to activate it. Adoption still requires S00 steward and S05, S11 and S12 consumer/reviewer approval, updated golden cases and a later steward-owned contract change under [the contract process](../../../contracts/README.md). No file under contracts/ was changed.

## Proposed clause for contracts/artifact/ARTIFACT_EVIDENCE_V1.md

For every Ed25519 key used by a TUF role, the public key MUST be exactly 32 bytes and encode a canonical, non-identity point in the prime-order Ed25519 subgroup. A signature MAY count toward a role threshold only when it is exactly 64 bytes, its R component is a canonical, non-identity point in that subgroup, its S component is a canonical scalar less than the Ed25519 subgroup order, and the signature verifies for that authorized key over the TUF canonical signed metadata. Thresholds count distinct authorized public keys; multiple key IDs for one public key cannot multiply its contribution. An ineligible or invalid signature MUST NOT contribute to the threshold. During root rotation, each consecutive new root MUST meet the old root's threshold and its own root threshold under these same checks; implementations MUST NOT skip an intermediate root version.

The rule applies to root, timestamp, snapshot, top-level targets and terminating channel-delegation metadata. It adds no JSON field, schema version, role, ABI or transport behavior. Existing canonicalization, duplicate-key rejection, exact target digest/length, expiry, assignment applicability and durable rollback policy remain independently required.

## Transition without reset

Before any cutover, preflight active, standby and successor root/role signers and all authorized metadata against the proposed rule. If noncompliant signatures can be replaced while the current authorized key set still meets threshold, regenerate the affected authenticated metadata at strictly increasing versions and preserve target identity, promotion ordinal and current rollback floors. If the root key set itself is noncompliant, use only a separately authorized independent trust-root enrollment or a fully authenticated consecutive root-rotation chain whose old and new thresholds both pass. If neither path is available, retain the existing trusted state and stop cutover. Do not clear or reset state, lower floors, skip root versions or use an implicit fallback.

## Candidate evidence and open gates

libsodium 1.0.22 is selected for native cryptographic primitive qualification; the comparator is test-only and no production cutover has occurred. The Go policy candidate and its 955-row primitive comparison are recorded in [the fixture notes](../../../tests/security/release/tuf/testdata/README.md) and [S09 handoff](../../handoffs/S09.md). The 27-case TUF corpus currently has only Go-oracle results; a maintained, pinned Windows/MSVC native TUF provider with exact Go differential coverage remains unqualified. This policy proposal does not authorize helper migration, service activation, release promotion or distribution. Exact-candidate Q01/Q12 and an authorized pinned inventory preflight remain required.
