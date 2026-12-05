# ADR-005 · One TUF release model with Ed25519

**Status** · Recommended. P2 qualifies provider and filesystem/time behavior. Production keys and trust distribution require approval.

Legacy Motchi uses a JSON/base64 Ed25519 envelope, SHA-256 target identity, compiled public keys, monotonic manifest sequence kept in mutable state and probation with an older signed fallback. Source A tests allow an equal sequence. Its manifest parser has no signed expiry field. Research C/D uses P-256, P1363 raw signature over exact payload, signed times with at most 24-hour validity, and an exact externally approved digest and sequence. Its trusted-bundle renewal is paired and scoped to QA. Installing an older trusted bundle during validity and clock trust remain limitations. Product has no legacy client migration requirement.

Use standard TUF metadata with trusted root, timestamp, snapshot, targets and terminating Stable/Beta/Dev delegations. Use Ed25519 and SHA-256 through the official Go TUF implementation. Verify key compatibility and exact maintained dependency versions against conformance tests in S05. TUF role expiry and publisher key thresholds are trust policy. Initial candidate thresholds are two of three independent offline root and targets keys; production custody and expiry windows require approval. Online roles never receive offline signing privileges. Add strictly typed signed custom fields for Motchi environment, product, artifact kind, display version, channel assignment, promotion ordinal, ABI range, supported profiles and compatibility bounds. Artifact identity derives from exact finalized byte SHA-256 and length. Use consistent snapshots and immutable hashed target names, and publish the timestamp after referenced metadata and files. Retain the referenced immutable metadata for a scoped refresh window. Interrupted refresh may retry from timestamp, while revoked targets remain denied by current service policy. Initial root is independently distributed. Use strictly consecutive authenticated root rotation, offline threshold root and targets keys, independently held production/test roots, protected low-privilege online timestamp and snapshot roles, and a backup/compromise drill. No client trusts unsigned JSON fields for authorization or selection.

Enforce trusted role versions/digests and per-channel accepted promotion ordinal/artifact digest before activation. The isolated development verifier uses durable transactional state under a lock. Production placement, storage and enrollment of trust state require OD-01/08/12 resolution within the original deployment constraints. A newer trusted metadata snapshot must not reauthorize a lower accepted target ordinal. Fail closed on same ordinal/different identity, corrupted state or unsafe clock. Detect clock regression against protected accepted time with approved skew/renewal and fail closed outside that margin. Missing state on an existing installation requires trusted re-enrollment. New installations get current root and minimum policy from the approved distribution channel. Same-user privileged store rollback remains a limitation until trust state protection is demonstrated. Use one environment-scoped monotonic ordinal allocator for channel assignments. Dev/Beta/Stable promotion uses the same finalized verified artifact and a new signed assignment, without rebuilding or modifying artifact bytes. TUF freshness renewals may keep the same ordinal and exact bytes. Reversal uses higher metadata versions and a newly approved higher ordinal pointing to an eligible previously verified artifact. Review the source, tag, finalized bytes and evidence link for each promotion. [Release workflow](../../development/RELEASE_WORKFLOW.md) Run signing and mutation tests across TUF metadata and local storage. Single code path for all environments and channels. [TUF specification](https://theupdateframework.github.io/specification/v1.0.36/) · [Roles](https://theupdateframework.io/docs/metadata/) · [Go client](https://github.com/theupdateframework/go-tuf)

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

## Amendment 2026-12-02 · Bounded native TUF development

The owner approves development and qualification of a Motchi-owned C++20 verifier for the existing bounded TUF release profile on Windows. The selected primitive provider is libsodium 1.0.22. The approved JSON dependency for this lane is nlohmann/json 3.12.0, pinned to the upstream source archive and reviewed digest. The verifier belongs in the standalone provisioning boundary. The maintained Go TUF implementation and existing Motchi policy remain the active path and differential reference until cutover is independently qualified and authorized.

The test-only proof at `40e217abda4e0bc1fdb6fb8b2781fa6a0ab3908c` matched nine selected Go cases for enrolled root, timestamp and snapshot. Two positive cases matched exact role version, SHA-256 and length. Seven rejection results matched at the same stage and category. Bounded parser checks rejected duplicates, excess depth and oversize. This establishes a practical implementation path for those assertions. [Feasibility report](https://github.com/m4teaaja/Motchi/blob/40e217abda4e0bc1fdb6fb8b2781fa6a0ab3908c/docs/quality/runs/standalone/native-tuf-prefix-feasibility.md)

## Amendment 2026-12-04 · Native standalone QA trust-state schema V1

S00 defines the native persisted record in [`standalone-qa-trust-state-v1.md`](../../../contracts/artifact/standalone-qa-trust-state-v1.md), with JSON Schema and synthetic corpus alongside it. V1 contains the native `State` semantic fields, an independent `schema: 1` version, and the environment/root, accepted role/channel floors, applicability identity and protected-time bindings. It has strict canonical JSON, a 65,536-byte maximum and typed failure stages. It does not import, migrate, dual-read, dual-write or downgrade Go schema 3 or legacy schema 2; unknown versions fail closed. Enrollment is explicit from an independently approved disposable root. The owner-approved QA path, NTFS, ACL, shared OS lock and missing-state rules are recorded in the schema contract. This is definition only: no store implementation, cutover, production placement, external anti-rollback mechanism or new trust policy is authorized.

Provider: native TUF/state producer and future isolated-store owner. Consumers: S05 Go policy/reference, S06 provisioner custody/offer, S09 standalone composition, S12 independent acceptance. Provider, consumers and independent review sign-off: **PENDING**. The amendment becomes adopted only after those reviews and fixture acceptance.

Continue by closing the recorded parser and canonicalization differences, then implement the remaining existing Go profile semantics. Qualify specification version and duplicate signature-key handling, exact canonical bytes and repository graph links, authorized role thresholds and key separation, expiry and trusted clock, both thresholds on each consecutive root rotation, terminating channel delegation, compatibility and assignment applicability, exact target identity, and durable rollback floors. Require the complete Go differential corpus, targeted negative and parser resource-bound tests, provenance and SBOMs for pinned dependencies, and independent S12 review. The strict Ed25519 contract proposal still requires steward adoption and valid migration evidence.

This approval covers engineering and qualification. Exact-package Q01/Q10/Q12, authorized signer and inventory preflight, the supported Windows helper lifecycle, and a separately reviewed cutover remain required. Keep one active release policy for each approved profile. Preserve all floors and the existing promotion authority throughout migration.

## Amendment 2026-12-04 · S05a monotonic state transitions

The standalone QA state V1 definition now specifies writer transitions, enrollment/loss handling, and current-root binding as well as load-time relationships. It follows the incumbent `release/policy/state.go` operations: `Accept` can write an accepted-only record; `AcceptApplicable` commits accepted and applicability entries together; and `RotateRoot` advances one authenticated consecutive root while preserving all accepted and applicability records. Both acceptance paths preserve the current root, compare shared role floors against every accepted channel, enforce same-version identity and ordinal/delegated-role rules, and preserve the trusted-time floor. Same-ordinal applicability preserves exact target, assignment target, delegated role and expiry. V1 enrollment is standalone QA only and requires an explicit trusted first-enrollment input; a steward-default marker distinguishes a missing record while the marker remains, while complete directory removal remains indistinguishable from first use. Startup binds the complete current root identity supplied by the trusted source, including after an authenticated rotation from the initial enrolled root. The test-only enrollment/binding and transition checkers cover the two reproduced cases and the marker matrix. No store, frozen schema, release policy, verification policy, or owner authorization is changed. Provider/consumer review and independent acceptance remain pending.

## Amendment 2026-12-04 · S05a rework 6 Accept / AcceptApplicable parity

The V1 transition rules now derive `Accept` and `AcceptApplicable` separately from `Store.Accept` and `checkApplicableFloor` in `release/policy/state.go`. `Accept` allows a same-ordinal channel-role version refresh for an accepted-only record when the target is unchanged; if an applicability floor exists, the candidate must match its target and channel-role identity exactly. `AcceptApplicable` requires an exact accepted target and channel-role identity at the same ordinal, and preserves the complete existing applicability identity. The contract test compares these accept/reject cases against the real Go `Store` writer using disposable temporary state. Review of the remaining Transitions clauses found no other over- or under-restriction against the two functions. No policy implementation, frozen schema, release policy, verification policy, or owner authorization is changed; independent provider/consumer review remains pending.

## Amendment 2026-12-05 · S05a rework 8 enrollment marker

The standalone QA enrollment marker is now an exact three-field UTF-8 JSON object: `schema` (integer constant `1`), `environment` (constant `"test"`), and `initialRoot` (exact `version`, lowercase SHA-256, and byte `length` identity). The marker is limited to 512 bytes as a steward default and uses the V1 canonical JSON rules. The enrollment schema's non-description constraints are pinned by SHA-256 `9201273cad1b7c9733ae5949ce40acf5a73447d44d60722f6c2e2e5d0363d7cf`.

Load validation strictly decodes and validates the marker, compares its complete initial identity with the independently supplied anchor, compares request/marker/record environments, then authenticates the consecutive root chain and compares the record root with the resulting current identity. The record root is never compared with the marker's initial root after rotation. The byte corpus asserts category and stage for malformed marker cases, including oversize input. Restart vectors accept initial root N with record root N+1 when the chain authenticates N→N+1 and reject a record root that differs from that chain result as `STATE_BINDING` at `OPERATION_BINDING`. These are contract-model tests; they do not qualify a persistent store. No frozen state-record schema, implementation, release policy, or owner authorization changed. Provider/consumer review and independent acceptance remain pending.

## Amendment 2026-12-04 · S05a rework 3 publication custody

Publication result, byte-authority and caller-recovery semantics are defined only by the ordered table in [standalone-qa-trust-state-v1.md](../../../contracts/artifact/standalone-qa-trust-state-v1.md#errors-and-publication). This amendment's former outcome summary is superseded by that table; no separate recovery instruction is established here. Provider/consumer review and independent acceptance remain pending.

## Proposed amendment 2026-12-02 · Strict Ed25519 role policy

**Review-only; not active.** The owner approved this proposal in principle, without authorizing activation. Adoption remains subject to S00 steward and listed-consumer review. S09 proposes requiring canonical non-identity prime-order Ed25519 public keys, canonical non-identity prime-order signature R points, and canonical S < L scalars before an authorized signature can count toward a TUF role threshold. Consecutive root rotation must satisfy both the prior and next root thresholds. The proposal preserves schema v1 and all existing canonical metadata, exact target, expiry, applicability and rollback requirements. The frozen contract remains unchanged until S00 and its listed consumers approve the proposal and golden cases. libsodium 1.0.22 is selected for native Ed25519 primitive qualification only; native TUF/provider cutover remains pending. Before transition, preflight active/standby/successor signers; regenerate authenticated metadata with eligible signers or use only authorized consecutive root rotation or independent enrollment. Never reset trust state or rollback floors. See [the proposed clause](../../development/proposals/STRICT_ED25519_RELEASE_POLICY_PROPOSAL.md) and [S09 handoff](../../handoffs/S09.md). Native TUF-provider qualification, exact Q01/Q12, and authorized inventory preflight remain separate gates.

## Amendment 2026-12-05 · S05a rework 10 record negative stages

Record loading separates strict decode/schema/canonical/relationship validation from caller binding. A structurally valid record with an allowed environment other than the caller's requested environment decodes successfully, then fails as `STATE_BINDING` at `OPERATION_BINDING`. Record negatives must assert the category and stage produced by running the model on the bytes. Single-defect evidence is checked against a valid record; legacy fixtures that replace multiple semantic paths are called out in the S05 handoff and are not represented as one-defect examples.

The verifier-supplied Go `ClockPolicy` must satisfy the existing `ClockPolicy.Valid` requirements: `Earliest >= Unix(0, 1)`, `Latest > Earliest`, `Latest <= Unix(0, INT64_MAX)`, and `0 <= MaxRegression < Latest-Earliest`. Invalid policy is rejected before state-file access as `CLOCK_UNTRUSTED` at `REQUEST_VALIDATION`, reusing the existing category. It is not a record-schema failure. This clarification changes no schema constraint, persisted field, release policy implementation, or store behavior. No provider cutover or production authorization is implied; independent review remains pending.

## Amendment 2026-12-05 · S05a rework 12 review corrections

The V1 `Accept` wording now scopes the exact delegated-role requirement to the applicability floor's own ordinal; a lagging applicability floor at 10 does not prevent the incumbent Go `Store.Accept` from accepting a newer role at accepted ordinal 11 with the exact same target. The parity corpus covers that case against the real Go store. Publication `SUCCESS` means only that the state gate passed; offer or activation still requires the applicable signed assignment, exact verified payload, and remaining startup checks. The publication contract now requires qualified durability before `SUCCESS`, maps any post-boundary durability failure (including successful replacement followed by failed durability) to `STATE_DURABILITY_UNCERTAIN`, and defines the next-process full-load oracle: before the replacement primitive is invoked, committed files retain their prior state; after invocation completes and before reopen, old or intended complete bytes may be observed. Marker and record publication phases remain separately specified. Restart binding authenticates the chain from the initial root and permits only immediate `RotateRoot` when the committed root is one authenticated step behind; roots outside the chain and all other operations in that state fail as `STATE_BINDING`. The record-negative audit pins every intended path and exact value with typed JSON numbers, requires every pinned fixture to exist, and demonstrates that substituting the staging fixture for `wrong_root` fails. These remain contract/model checks and do not qualify a native store or durability provider. No frozen schema, release policy, store implementation, or owner authorization changed; independent review remains pending.

## Amendment 2026-12-05 · Symbol files and the reproducibility gate (BLD-01)

**Owner decision.** Linker program databases (`.pdb`) of shipped images are not part of the distribution package and are not part of the mandatory byte-for-byte reproducibility comparison. Reason: pinned `link.exe` 14.44 wrote different PDB bytes for identical inputs under the tested `/Brepro /DEBUG:FULL` settings; no supported setting tested made them identical ([S11 handoff](../../handoffs/S11.md)). No further work is required on PDB byte identity.

**The exemption covers PDB files only.** Every shipped EXE, DLL, static library and other distributed file keeps the existing reproducibility requirement. A difference in an executable is not exempt, including timestamp or CodeView fields.

**Build rule.** Shipping targets write their linker PDB to `<build>/symbols/`, outside `<build>/ship/`. The `foundation_ship_has_no_symbols` test and `release/packaging/repro_compare.py` fail when a PDB is inside the distribution tree.

**Inventory rule.** For the Windows MSVC Release ship tree, the committed `release/packaging/windows-msvc-release-ship-inventory.txt` is the authoritative 15-file ship set; both the symbol scan and BLD-01 comparison reject any missing or extra file.

**Archive requirements.** Symbols are archived separately with restricted access. Each archive entry binds the PDB to its build identifier, source commit, toolchain identity and exact EXE or DLL (SHA-256 and length), with the CodeView GUID and age of the image matching the PDB. Archiving refuses a mismatch, a missing PDB and an existing destination. The archive tool is **not implemented yet**, and the storage location, retention and access list for released builds are **open**; distribution stays blocked until they exist. This amendment changes no signing, TUF, expiry or authorization rule.
