# Standalone QA persisted trust state V1

**Status:** S00 steward definition; consumer and independent review pending. Standalone QA only. No native store implementation or provider cutover.

The wire shape is `standalone-qa-trust-state-v1.schema.json`. It is one UTF-8 JSON object with exactly its declared fields. Canonical bytes are compact JSON with no BOM or trailing newline, recursively sorted object keys by unsigned UTF-8 byte order, arrays in declared order, only required JSON string escapes, and base-10 integers without sign `+`, leading zero, fraction or exponent. Persisted strings are ASCII. Duplicate names, unknown names, invalid UTF-8, trailing data, noncanonical bytes and records over **64 KiB (65,536 bytes)** fail closed. 64 KiB is a steward default: it is the existing Go store ceiling, far above this fixed shape's bounded worst case, and permits pre-allocation rejection. Oversize tests generate the boundary and boundary-plus-one inputs.

## Fields and bounds

| Field | Type and bound | Meaning / source |
| --- | --- | --- |
| `schema` | integer, exactly `1` | Native persisted format version; does not equal Go schema 3. |
| `environment` | enum `local`, `test`, `staging`, `production` | Selected trust environment, bound to the operation. |
| `root` | metadata identity | Independently enrolled root: version 1..2^53−1, lowercase SHA-256, length 1..512,000. |
| `lastTrustedUnixNano` | signed JSON integer, 1..INT64_MAX | Protected accepted-time floor in Unix nanoseconds. Clock plausibility and regression policy are external required inputs. |
| `accepted` | object keyed by at most `stable`, `beta`, `dev` | One monotonic accepted record per populated channel; empty object is valid at enrollment. |
| `accepted[*].target` | exact target identity | Name is `<sha256>.<suffix>`; digest lowercase SHA-256; length 1..128 MiB. |
| `accepted[*].promotionOrdinal` | 1..2^53−1 | Signed channel promotion floor. |
| `accepted[*].channel` | channel enum | Must equal its map key. |
| `accepted[*].roles` | exact five role identities | `root` (≤512,000 bytes), `timestamp` (≤16,384), `snapshot` (≤2,000,000), `targets` and `channel` (each ≤5,000,000); each version 1..2^53−1, digest lowercase SHA-256 and length positive. |
| `accepted[*].acceptedAtUnixNano` | 1..INT64_MAX | Time when this accepted record advanced. Must not exceed top-level time floor. |
| `applicability` | object keyed by at most the three channels | Optional signed assignment/applicability floors; empty at enrollment. |
| `applicability[*].assignmentTarget` | exact assignment identity | Name is `<channel>/<target-name>.assignment.json`; digest lowercase SHA-256; length 1..8,192. |
| `applicability[*].target` | exact target identity | Same complete identity as the corresponding accepted target when ordinals are equal. |
| `applicability[*].promotionOrdinal` | 1..2^53−1 | Signed applicability ordinal, no greater than accepted channel ordinal. |
| `applicability[*].channelRole` | metadata identity | Exact delegated role version/digest/length, length 1..5,000,000. |
| `applicability[*].applicabilityExpiresAt` | UTC whole-second RFC3339 `YYYY-MM-DDTHH:MM:SSZ` | Signed semantic expiry. Equality to effective trusted time is expired. |

These are field bounds, not authorization. At load, all identities and relationships are validated together. The enrolled root identity must be valid; each accepted `roles.root` is the same identity or an earlier accepted identity consistent with root continuity. Every pair of accepted channel records must have comparable shared root/timestamp/snapshot/targets floors; equal versions bind equal complete identities. Applicability keys must have an accepted record. Its assignment name binds channel and target name; its ordinal cannot exceed the accepted ordinal; its delegated role cannot be ahead of or inconsistent with the accepted channel floor. At equal ordinal, target and delegated role identities must be exact. At operation time the requested environment must match. Authenticated root rotations are consecutive and checked by the provider against both thresholds before this store transition. Expiry is the earliest authenticated role/applicability expiry; equality is expired. Clock skew may clamp accepted time to its previous floor but never extend signed expiry.

## Mapping and exclusions

The native test model's Go-shaped `State` input maps directly: `schema`, `environment`, `root`, `lastTrustedUnixNano`, `accepted` (target, ordinal, channel, five roles and accepted time), and `applicability` (assignment target, target, ordinal, delegated role and applicability expiry). Its `Verified` input is transient authenticated evidence and is not stored. `ClockPolicy`, operation time, candidate custom metadata, source commit, evidence digest, TUF graph bytes, signatures, role names beyond the channel identity, and `expires` are inputs/derived checks, not persisted fields. The provider has already authenticated those facts before the state transition.

The Go `releasepolicy.State` schema 3 has the same semantic fields; V1 maps each one by name and meaning, with V1's own `schema: 1` marker. The Go `legacyState` schema-2 shape and `upgrade` behavior are intentionally not carried. `Store.Path`, `Store.Clock`, `Store.ClockPolicy`, and `Store.Timeout` are store configuration, not record fields, and are intentionally not carried either. Neither Go record's in-memory map iteration order nor its `json.Marshal` output defines V1 bytes. This contract does not carry Go-only compatibility behavior or error strings. V1 does not import any Go/native legacy state, migrate, dual-read, dual-write, downgrade, or reset. Unknown schema/version fails closed. V1 enrollment creates only a new native store from the explicitly approved disposable QA root; a format transition requires a separately reviewed future version and migration authorization.

## Owner-approved storage profile and steward defaults

The owner-approved location is `%LOCALAPPDATA%\Motchi\qa\trust-state\<environment>`. It resolves to the current user's local profile, is shared by QA copies for that user and environment, and is not roaming. Use local NTFS only; reject network/removable volumes, reparse points, symlinks, hard links and other links. Directory and state-file access is limited to the current user and SYSTEM, with no inherited entries. One OS lock serializes all copies sharing the store. A two-second lock/transaction deadline, `state-v1.json` record name, `state-v1.lock` lock name, and same-directory random temporary name are steward defaults; the deadline adopts the current Go default. The 64 KiB record limit above is also a steward default. These defaults do not extend the owner-approved filesystem, ACL, enrollment or sharing rules.

First enrollment is one explicit action bound to a disposable test root independently supplied by the approved test trust anchor. It writes the empty V1 maps and current plausible time floor atomically and only if no record exists. Existing valid state yields `STATE_EXISTS`; missing state after enrollment yields `STATE_MISSING`, never implicit enrollment. No artifact, target, package, temporary file, Go state or older copy can enroll itself. This contract makes no resistance claim against administrator tampering, disk-image restore or rollback.

## Errors and publication

Stable typed categories are `INVALID_INPUT`, `STATE_EXISTS`, `STATE_MISSING`, `STATE_CORRUPT`, `STATE_IO`, `STATE_BINDING`, `STATE_TIMEOUT`, `CLOCK_UNTRUSTED`, `EXPIRED`, `ROLLBACK`, and `STATE_DURABILITY_UNCERTAIN`. Parsing/schema/canonical/size/path/ACL/identity/relationship failures map to `STATE_CORRUPT` at secure open/read/decode/validate. Expected environment or enrolled-root mismatch maps to `STATE_BINDING` during operation binding; a nonconsecutive or regressing authenticated transition maps to `ROLLBACK` during policy evaluation. Bad enrollment/candidate parameters map to `INVALID_INPUT` at request validation. Duplicate enrollment maps to `STATE_EXISTS` after locked read. Absence maps to `STATE_MISSING` at locked read. Lock deadline/cancellation before publication maps to `STATE_TIMEOUT` at acquisition/prepublication. Clock plausibility/regression failures map to `CLOCK_UNTRUSTED` during evaluation and immediately before publication; any applicable expiry hit including equality maps to `EXPIRED` at evaluation/prepublication. Filesystem I/O failures before replacement maps to `STATE_IO` at the failing operation. `STATE_DURABILITY_UNCERTAIN` is raised only when atomic replacement or its requested durability completion reports failure after the replacement boundary is entered; a temp-file flush failure before that boundary is `STATE_IO`.

The publication boundary is entry into atomic replacement of the committed record. Before that boundary, rejection leaves committed bytes unchanged; temp files are never authoritative. After it begins, cancellation cannot claim rollback. A durability error means old or new complete bytes may be authoritative: stop offer/activation, reopen under lock, strictly validate and determine state; if exact committed state cannot be established, fail closed and require separately trusted recovery/re-enrollment. No retry may proceed from a stale snapshot. A successful write is reopened and validated before offer/activation. OS locking covers load through publication and reopen. This defines semantics only; implementation/fault-injection remains separate work.

## Review participants

Provider: native TUF/state producer in `tests/security/standalone/native_tuf/state` and future isolated native store owner. Consumers: S05 Go policy/reference, S06 provisioner custody/offer, S09 standalone composition, S12 independent acceptance. Provider and each consumer review are **PENDING**; independent security review is **PENDING**. This document and schema are proposed until those reviews accept them.
