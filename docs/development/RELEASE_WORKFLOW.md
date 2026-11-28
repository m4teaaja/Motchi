# Release and channel workflow

Stable, Beta and Dev are authorized channels of one codebase and one release policy. The [repository setup record](GITHUB_SETUP.md) lists the GitHub controls configured in P00. No channel publication pipeline or release exists in this planning baseline. S00 implements CI and defines the artifact/evidence contract. S05 owns release trust and role verification. S11 delivers and exercises promotion in an isolated environment. Production activation requires S14 plus explicit owner authorization.

## Identity and traceability

| Object | Immutable record |
| --- | --- |
| Git source | Repository identity and full commit SHA from reviewed `main`, including the locked dependency and toolchain inputs. |
| Source tag | Approved annotated `v<version>` release-source tag points to the exact recorded commit once allocated. A tag may describe a candidate and conveys no channel permission. Never move or reuse a published tag. |
| Artifact | SHA-256 of exact finalized bytes, length, immutable object ID, platform and artifact kind. Record deterministic pre-sign hashes when OS signing changes bytes and fix finalized bytes before qualifying them. |
| Display version | Product build label embedded or otherwise bound to the artifact. Promotion does not modify it. Dev, Beta and Stable labels belong to signed channel metadata. |
| Evidence | Exact candidate hash and commit, build invocation, toolchain, attestation/SBOM, review, CI/run IDs, intended profiles and scoped acceptance results. Record when tests used a different hash or scope. |
| Release candidate | Approved immutable artifact set, source tag if assigned, required evidence bundle, eligibility and compatibility. A promotion points to this record. |
| Channel assignment | Environment, channel, target reference, current compatibility and monotonic promotion ordinal assigned by the release service. Commit SHA, display version, channel, promotion ordinal and TUF role versions are different fields. |

Use one monotonic allocator per release environment and persist each channel's accepted ordinal and digest. A channel refresh at the same ordinal must preserve artifact identity; role versions advance with signed metadata changes such as renewal. Rolling back software requires a new approved assignment at a higher ordinal referencing an eligible prior artifact. A released Git tag, target object or audit entry remains immutable.

## Promotion rules

- **Dev** publishes eligible candidates automatically from reviewed `main` once an isolated release environment and narrowly authorized publisher are active. Require PR review, successful checks for the actual merged SHA, provenance, tests, scans, artifact immutability and environment/compatibility checks. Validate the immutable candidate and its exact digest again at the publishing job. Missing controls block automated publication. Initial authorization covers isolated Dev only. Give automated publishing only the signing authority for the isolated Dev delegated role. Parent targets, root, Beta and Stable keys stay outside that job.
- **Beta** is an explicit owner-approved promotion of the same eligible verified artifact. Require reviewed Dev evidence, applicable Q gates, candidate-specific compatibility, performance/regression results, no relevant unresolved release blocker, a prepared forward recovery and an audit record. Review changes in entitlement or environment before promotion.
- **Stable** is an explicit owner-approved promotion of the same verified Beta artifact with required Beta observation, all scoped production profile, security, reliability, operational and recovery gates, independent review, exact artifact proof and separate distribution authorization. A code change creates a new candidate and repeats checks.
- **Publish safely.** Add immutable objects and signed delegated TUF channel assignments, verify expiration and role/target bindings, and atomically publish the timestamp last. Every artifact request is subject to current server entitlement. Publish a new assignment only after reviewing hash and policy. Compatible promotion within an approved environment changes metadata while reusing bytes. An isolated test-signed artifact, fixture identity or unqualified trust pair cannot become a production object merely by promotion.
- **Record operations.** Store append-only approvals, source/target/metadata hashes, role versions and fingerprints, channel, ordinal, actor, time, evidence and rollback linkage. Keep signer secrets and sensitive audit payloads outside source control. Coding agents prepare candidates and recommendations. Owner and authorized release operators approve Beta, Stable and distribution. Signer access is separate from routine CI and PRs.

A future administrative interface exposes read-only candidate/audit views to scoped operators and narrowly authorized approval/promotion actions with MFA, dual control as policy demands, review of exact digests, idempotency and audit. Preserve role separation and the same release policy used by automation. [Release trust ADR](../architecture/decisions/ADR-005-release.md)
