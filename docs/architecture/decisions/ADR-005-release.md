# ADR-005 · One TUF release model with Ed25519

**Status** · Recommended. P2 qualifies provider and filesystem/time behavior. Production keys and trust distribution require approval.

Legacy Motchi uses a JSON/base64 Ed25519 envelope, SHA-256 target identity, compiled public keys, monotonic manifest sequence kept in mutable state and probation with an older signed fallback. Source A tests allow an equal sequence. Its manifest parser has no signed expiry field. Research C/D uses P-256, P1363 raw signature over exact payload, signed times with at most 24-hour validity, and an exact externally approved digest and sequence. Its trusted-bundle renewal is paired and scoped to QA. Installing an older trusted bundle during validity and clock trust remain limitations. Product has no legacy client migration requirement.

Use standard TUF metadata with trusted root, timestamp, snapshot, targets and terminating Stable/Beta/Dev delegations. Use Ed25519 and SHA-256 through the official Go TUF implementation. Verify key compatibility and exact maintained dependency versions against conformance tests in S05. TUF role expiry and publisher key thresholds are trust policy. Initial candidate thresholds are two of three independent offline root and targets keys; production custody and expiry windows require approval. Online roles never receive offline signing privileges. Add strictly typed signed custom fields for Motchi environment, product, artifact kind, display version, channel assignment, promotion ordinal, ABI range, supported profiles and compatibility bounds. Artifact identity derives from exact finalized byte SHA-256 and length. Use consistent snapshots and immutable hashed target names, and publish the timestamp after referenced metadata and files. Retain the referenced immutable metadata for a scoped refresh window. Interrupted refresh may retry from timestamp, while revoked targets remain denied by current service policy. Initial root is independently distributed. Use strictly consecutive authenticated root rotation, offline threshold root and targets keys, independently held production/test roots, protected low-privilege online timestamp and snapshot roles, and a backup/compromise drill. No client trusts unsigned JSON fields for authorization or selection.

Enforce trusted role versions/digests and per-channel accepted promotion ordinal/artifact digest before activation. The isolated development verifier uses durable transactional state under a lock. Production placement, storage and enrollment of trust state require OD-01/08/12 resolution within the original deployment constraints. A newer trusted metadata snapshot must not reauthorize a lower accepted target ordinal. Fail closed on same ordinal/different identity, corrupted state or unsafe clock. Detect clock regression against protected accepted time with approved skew/renewal and fail closed outside that margin. Missing state on an existing installation requires trusted re-enrollment. New installations get current root and minimum policy from the approved distribution channel. Same-user privileged store rollback remains a limitation until trust state protection is demonstrated. Use one environment-scoped monotonic ordinal allocator for channel assignments. Dev/Beta/Stable promotion uses the same finalized verified artifact and a new signed assignment, without rebuilding or modifying artifact bytes. At an accepted ordinal, a freshness renewal may advance only timestamp, snapshot and top-level targets role versions/expiry under the existing verifier policy. It must preserve the exact authenticated channel-role identity, artifact identity, signed assignment companion and applicability expiry. If a re-sign or replacement changes the authenticated channel-delegation identity, it requires a properly authorized higher promotion ordinal, a higher-version channel role and a signed assignment even when the artifact bytes are identical. Reversal uses higher metadata versions and a newly approved higher ordinal pointing to an eligible previously verified artifact. Review the source, tag, finalized bytes and evidence link for each promotion. [Release workflow](../../development/RELEASE_WORKFLOW.md) Run signing and mutation tests across TUF metadata and local storage. Single code path for all environments and channels. [TUF specification](https://theupdateframework.github.io/specification/v1.0.36/) · [Roles](https://theupdateframework.io/docs/metadata/) · [Go client](https://github.com/theupdateframework/go-tuf)

## Amendment 2026-11-29

OD-08 and OD-11 allow eligible Dev publication by agents after required checks in an approved environment. Only the owner can promote and publish Beta or Stable. Promote the same verified bytes via signed assignments. Maintain audit records, separate development and production trust, protect root keys outside routine build infrastructure and exclude research keys from production. Agents propose custody, quorum, rotation, expiration, recovery, freshness and revocation policy. Production key policy and independent initial trust placement remain open prerequisites. OD-12 prohibits persistent runtime bytes and requires fresh authorization and download every start. Keep rollback-floor and root state separate from runtime bytes and device authorization. Existing monotonicity, clock, expiry and fail-closed controls still apply. The earlier installation and pending OD-12 language is superseded. [Owner decisions](../../OWNER_DECISIONS.md)

## Amendment 2026-12-02 · Isolated repository authoring

The contract baseline review found that the frozen compatibility target custom,
assignment/evidence records, signed assignment companion descriptor and
terminating `stable`, `beta`, and `dev` TUF delegations already cover S09a and
local QA authoring. Reuse those schemas and golden vectors unchanged. The
authoring implementation is in `release/repository`; its deterministic
`inventory-v1.json` only indexes existing metadata, exact target bytes,
assignment companion and evidence files for the local service adapter. It adds
no trust root, signer role, endpoint, compatibility value, runtime ABI or
target-fetch request.

The authoring call accepts an independently enrolled root and role-specific
`signature.Signer` instances. It binds TUF target hash and length to the exact
input bytes; signs the existing assignment and applicability descriptor in the
terminating channel role; rejects expired metadata, invalid role keys, and
non-advancing role versions or promotion ordinals; then verifies the complete
repository through the qualified TUF client before writing. A prior export is
reverified against the same root before its signed role and ordinal floors are
used. The QA CLI only writes local/test Dev repositories. Beta and Stable in
the API require an injected approval gate to return an owner approval over the
exact candidate; the CLI has no Beta/Stable or production operation. TUF
signing uses caller-supplied HSM/KMS-capable signers; no production key custody
is implemented or authorized here.

This authoring path does not change policy: only disposable roots may be used
for QA, external channel promotion still requires the release workflow, and
production release, key custody, initial trust distribution and owner
approvals remain open under OD-08/OD-11. The CLI's QA Dev approval reference is
not production eligibility evidence. Same-ordinal metadata freshness renewal
is not implemented by this initial authoring operation; an authored promotion
must advance the ordinal and role versions. Existing expiry, exact-byte,
channel authorization and rollback rules remain in force.

The first QA bootstrap is fenced by an owner-only intent marker in the
disposable key directory. It binds the enrolled root, exact artifact/evidence
hashes, role versions, ordinal and output destination before the export is
written. An exact same-intent retry is allowed only to recover an interrupted
first write; a different request or destination requires `-previous` or a new
disposable root. A corrupt marker fails closed and is not reset in place.

Offline evidence handling validates the existing evidence schema and binds its
artifact digest and length, but does not independently authenticate GitHub run
records or execute Q01/Q12. The caller must supply evidence already reviewed by
the authorized CI and local-test process. The S09a positive fixture uses
explicitly marked synthetic evidence only to exercise the signed inventory and
startup chain; it is not release evidence.

## Proposed amendment 2026-12-02 · Strict Ed25519 role policy

**Review-only; not active.** The owner approved this proposal in principle, without authorizing activation. Adoption requires an ADR amendment, review by the S00 contract steward and every listed Artifact/evidence/channel-assignment v1 consumer (CI, S05, S11 and S12), updated golden fixtures and contract tests, followed by a steward-owned contract change. S05 owns the release verifier/provider, S11 release operations, and S12 independent review; no such approvals are claimed here. S09 proposes requiring canonical non-identity prime-order Ed25519 public keys, canonical non-identity prime-order signature R points, and canonical S < L scalars before an authorized signature can count toward a TUF role threshold. Consecutive root rotation must satisfy both the prior and next root thresholds. The proposal preserves schema v1 and all existing canonical metadata, exact target, expiry, applicability and rollback requirements. The frozen contract remains unchanged pending that process. At an accepted ordinal, only timestamp, snapshot and top-level targets role versions/expiry may advance under existing freshness logic; the exact authenticated channel-role identity, artifact identity, signed assignment companion and applicability expiry must remain unchanged. A re-sign or replacement that changes the authenticated channel metadata identity requires a properly authorized higher ordinal, higher-version channel role and signed assignment, even for an identical artifact. libsodium 1.0.22 is selected for native Ed25519 primitive qualification only; native TUF/provider cutover remains pending. Before transition, preflight active/standby/successor signers; renew eligible top-level freshness metadata without changing channel identity or assignment binding, or issue changed channel metadata only under a properly authorized higher-ordinal assignment. For root-key remediation use only authorized consecutive root rotation or independent enrollment. Never reset trust state or rollback floors. See [the proposed clause](../../development/proposals/STRICT_ED25519_RELEASE_POLICY_PROPOSAL.md) and [S09 handoff](../../handoffs/S09.md). Native TUF-provider qualification, exact Q01/Q12, and authorized inventory preflight remain separate gates.

## Amendment 2026-12-02 · Bounded native TUF development

The owner approves development and qualification of a Motchi-owned C++20 verifier for the existing bounded TUF release profile on Windows. The selected primitive provider is libsodium 1.0.22. The approved JSON dependency for this lane is nlohmann/json 3.12.0, pinned to the upstream source archive and reviewed digest. The verifier belongs in the standalone provisioning boundary. The maintained Go TUF implementation and existing Motchi policy remain the active path and differential reference until cutover is independently qualified and authorized.

The test-only proof at `40e217abda4e0bc1fdb6fb8b2781fa6a0ab3908c` matched nine selected Go cases for enrolled root, timestamp and snapshot. Two positive cases matched exact role version, SHA-256 and length. Seven rejection results matched at the same stage and category. Bounded parser checks rejected duplicates, excess depth and oversize. This establishes a practical implementation path for those assertions. [Feasibility report](https://github.com/m4teaaja/Motchi/blob/40e217abda4e0bc1fdb6fb8b2781fa6a0ab3908c/docs/quality/runs/standalone/native-tuf-prefix-feasibility.md)

Continue by closing the recorded parser and canonicalization differences, then implement the remaining existing Go profile semantics. Qualify specification version and duplicate signature-key handling, exact canonical bytes and repository graph links, authorized role thresholds and key separation, expiry and trusted clock, both thresholds on each consecutive root rotation, terminating channel delegation, compatibility and assignment applicability, exact target identity, and durable rollback floors. Require the complete Go differential corpus, targeted negative and parser resource-bound tests, provenance and SBOMs for pinned dependencies, and independent S12 review. The strict Ed25519 contract proposal still requires steward adoption and valid migration evidence.

This approval covers engineering and qualification. Exact-package Q01/Q10/Q12, authorized signer and inventory preflight, the supported Windows helper lifecycle, and a separately reviewed cutover remain required. Keep one active release policy for each approved profile. Preserve all floors and the existing promotion authority throughout migration.
