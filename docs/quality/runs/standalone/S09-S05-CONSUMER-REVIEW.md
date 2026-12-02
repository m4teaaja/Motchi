# S09 strict Ed25519 · S05 consumer review

**Date:** 2026-12-02

**Role:** S05 release-verifier consumer

**Session:** `01a235f9-19f5-7e02-9646-cc346f581d04`

**Task:** `/root/luna_s05_consumer`

**Reviewed source:** `codex/s09-strict-ed25519` at `0010f3083a253789f84210bc08d7a067c53ea16d`

**Scope:** strict Ed25519 admission, role thresholds and root rotation, metadata/target binding and canonical checks, expiry, durable applicability floors, and provider/cutover evidence.

## Disposition

**PASS** for scoped S05 consumer compatibility of the Go verifier changes reviewed here. No implementation defect was found in the inspected paths. **BLOCKED** for strict-policy activation, native verifier/provider cutover, or release acceptance: this review does not supply the required S00 steward and other consumer approvals, a qualifying native full-TUF differential, active signer/inventory preflight, exact Q01/Q12 release evidence, or production storage assurance.

The strict policy is additive to the frozen signed metadata schema and preserves the existing role graph and threshold semantics. The implementation uses pinned `go-tuf/v2` v2.6.0 with `filippo.io/edwards25519` v1.2.0. The proposed clause and ADR correctly retain review-only status; this consumer review is not contract activation approval.

## Review results

- **A/R/S admission and thresholds:** public keys and signature R points must decode canonically, be nonidentity and prime-order; S must be a canonical scalar below L. Invalid authorized signatures are excluded before the existing TUF threshold is rechecked, while the original envelope is retained. The 955-row corpus pins its digest and records third-party fixture provenance and license. The separate strict-signature test preserves a two-key threshold and confirms a malformed signature cannot count. The root fixtures use two-of-three thresholds; rotation tests reject insufficient old-root or new-root signatures and accept a consecutive rotation only when both thresholds pass.
- **Metadata and bytes:** bounded duplicate-free JSON scanning rejects duplicate members and trailing data before provider parsing. Upstream TUF verification checks role signatures, versioning and parent metadata length/SHA-256 links. Persisted role floors bind version, exact envelope digest and length; root enrollment and rotation bind exact root bytes. Target verification binds repository path, exact payload length and SHA-256. Expiry is checked at the effective clock for root, each metadata role, the whole chain and the signed applicability descriptor; equality is expired. The reviewed fixtures cover mixed graphs, malformed/duplicate metadata, wrong role/key, payload corruption/truncation and expiry boundaries.
- **Durable applicability:** the scoped store records the signed assignment identity, target, promotion ordinal, channel-role identity and applicability expiry. The same-ordinal freshness case advances top-level roles while retaining the exact channel role and assignment facts. Changed channel-role identity or applicability at the same ordinal is rejected before target request, and rejection tests assert state bytes remain unchanged. V1 acceptance cannot erase the V2 floor; schema-2 migration creates an empty V2 map without inventing a floor. Store APIs have no reset operation and corrupt/missing state fails closed for acceptance. The documented same-user privileged rollback/deletion limitation remains open until protected production storage is approved and demonstrated.
- **Provider and cutover:** the Go TUF provider remains the reference. The checked-in native comparison is primitive Ed25519 only; it is not a native TUF provider and does not qualify whole-graph parity. The 27-case native-verifier parity corpus was not run against a native provider. No authorized signed inventory or active/standby/successor signer set was available for preflight in the reviewed evidence. The proposal correctly requires signer preflight and prohibits reset, floor lowering, skipped root versions and implicit fallback.

## Open findings and evidence gaps

1. **Positive higher-ordinal channel-identity change is not demonstrated end to end.** The state code permits a changed channel identity only with a higher promotion ordinal and higher channel-role version, and tests reject same-ordinal changes. The inspected TUF/applicability fixture suite does not include a positive signed repository case showing changed channel metadata plus a signed assignment at an authorized higher ordinal. Add that golden/contract test before claiming the cutover transition matrix complete. Status: **NOT_RUN** for this case; no contrary behavior observed.
2. **Native provider qualification remains blocked.** Primitive parity does not establish TUF canonicalization, threshold/delegation, expiry, exact-target, root rotation, rollback or applicability parity. Keep native cutover blocked until a maintained pinned provider passes the full Go differential and Windows ABI/CFG/CET requirements.
3. **Activation approvals and release inputs remain outstanding.** ADR-005 lists the S00 steward and CI, S05, S11 and S12 consumer reviews, updated golden fixtures and a steward-owned contract amendment as prerequisites. Active signer/inventory preflight, exact Q01/Q12, and protected production state assurance are separate requirements; none are granted by this review.

## Focused checks

Command, using the pinned Go 1.27.4 executable from the authorized standalone-s09 tool bundle:

```powershell
go.exe test -count=1 ./release/policy/tuf ./release/policy ./tests/security/release/tuf ./tests/security/release
```

**PASS** — all four packages passed on the reviewed source SHA. The strict Ed25519 Go corpus ran as part of `tests/security/release/tuf`. **NOT_RUN** — native Ed25519 comparator, because no comparator executable was supplied; native full-TUF differential and Q10/Q12 release acceptance were not run by this consumer review.

## Next action

Keep the proposal review-only. Have the S00 steward coordinate the remaining consumer approvals and golden fixture amendment. Add the positive higher-ordinal changed-channel repository case, then complete signer/inventory preflight and full provider qualification before any cutover decision. Preserve existing floors and use only authenticated consecutive root rotation or independently authorized enrollment for root remediation.
