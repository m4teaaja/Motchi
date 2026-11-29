# Artifact and evidence contract v1

**Version** · 1, frozen by S00 on 2026-11-29 from the [release workflow](../../docs/development/RELEASE_WORKFLOW.md) and [ADR-005](../../docs/architecture/decisions/ADR-005-release.md). **Steward** · S00. **Consumers** · CI (`.github/workflows/ci.yml` writes evidence records), S05 (signed assignments), S11 (candidate packaging, promotion, audit), S12 (review). **Files** · [`evidence-v1.schema.json`](evidence-v1.schema.json), [`channel-assignment-v1.schema.json`](channel-assignment-v1.schema.json), [`fixtures/`](fixtures/). **Reference validator** · `tests/contract/artifact` and `go run ./tests/contract/artifact/cmd/evidencecheck <file>`.

## Traceability chain

```text
source commit (40 hex, reviewed main or PR head)
  -> optional immutable annotated tag v<semver> (name + tag object)
    -> artifact identity: SHA-256 + length of the exact finalized bytes
      -> CI/candidate evidence record (this contract): toolchain lock digest, invocations, run ID, checks,
         ci-gate conclusion, scoped Q results bound to artifact digests
        -> later: signed channel assignment record (environment, channel, target, promotion ordinal,
           evidence digest, approvals, signed delegated role version)
```

Each link is a separate immutable record. A commit SHA, a display version, a channel, a promotion ordinal and a TUF role version are different fields and are never derived from one another.

## Evidence record rules

- `source.repository` is `m4teaaja/Motchi`. `source.commit` is the full SHA the run built. `source.tag` is null or an immutable `v<semver>` tag with its tag object SHA. A tag conveys no channel permission.
- `build.toolchainLockSha256` is the SHA-256 of `build/toolchains/toolchain-lock.json` as built. `build.matchesLock` records whether the resolved toolchain matched the lock (hosted runners report `false` honestly; locked release runners are S11 scope).
- `artifacts` lists exact digests and lengths. PR CI records may list none.
- `ci.gate.conclusion` is `success` if and only if every listed check concluded `success`. A skipped or cancelled required check can never produce a successful gate.
- `tests` use the test strategy classes PASS, FAIL, BLOCKED and NOT_RUN. A non-null `artifactSha256` must name an artifact in the same record, so a result cannot be claimed for bytes that were not recorded. A different hash or scope is a different record.
- `channelAssignment` is always null. CI never assigns a channel, signs metadata or records approvals.
- Records are at most 64 KiB, strict JSON with closed objects. No credential, token, key, absolute workstation path or unredacted log content.

## Channel assignment record rules

- Produced only by the release service after review, never by a PR job. It references an existing evidence record by digest and an immutable target whose name begins with its SHA-256 (TUF consistent snapshot).
- `dev` may be approved by `automation-dev` (eligible reviewed main, isolated Dev environment and narrowly scoped Dev signing role). `beta` and `stable` require an `owner` approval and may not carry an automation approval.
- `signedRole.role` equals the channel, and `signedRole.version` is the delegated role metadata version that carries the assignment.
- `promotionOrdinal` comes from the one environment-wide monotonic allocator. Promotion reuses the same bytes. Rolling back software is a new assignment at a higher ordinal pointing to an eligible earlier artifact.

## Change control

A change to either schema requires the steward, review by S05 and S11, updated corpus cases and an ADR-005 amendment where trust or approval policy changes.
