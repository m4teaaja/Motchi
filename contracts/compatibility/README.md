# Compatibility contract v1

**Version** · 1, frozen by S00 on 2026-11-29. **Steward** · S00. **Consumers** · S05 (release policy and signed metadata), S06 (target selection), S07 (immutable inventory, equality only), S11 (publication). **Files** · [`allowed-values-v1.json`](allowed-values-v1.json) (the single allowed-value namespace), [`profiles-v1.json`](profiles-v1.json) (profile registry), [`target-custom-v1.schema.json`](target-custom-v1.schema.json) (signed target custom metadata), [`fixtures/target-custom/`](fixtures/target-custom/) (valid/invalid corpus). **Reference validator** · `tests/contract/compatibility` (test-only).

## Profiles

A profile names one supported host environment. V1 defines exactly one: `standalone-dev-windows-x64`, the Motchi-owned standalone host on Windows 11 x64 (build 22000 or later), Runtime V1 major 1 from minor 0, Runtime V1 profile ID 1, synthetic frame samples only. It requires the Runtime V1 binding host capabilities (`surface_events`, `non_reentrant_events`, `stop_before_surface_destroy`, `no_unload_while_active`). No game host profile exists. A Minecraft 26.3 profile can only be added after OD-01 approval, an ADR amendment and qualifying evidence, and it then receives a Runtime V1 profile ID from the reserved range `0x1000+`.

## Signed target custom metadata

Every TUF target entry carries `custom.motchi` with exactly these fields. Unknown, missing, duplicate or wrongly typed fields fail closed. Artifact identity is the TUF target `length` and `hashes.sha256` of the exact finalized bytes, never a custom field.

| Field | Rule |
| --- | --- |
| `schema` | `1` |
| `environment` | `local`, `test`, `staging` or `production`; must equal the verifier's configured environment |
| `product` | `motchi` |
| `artifactKind` | `standalone-runtime-exe` (the only executable target in the foundation) |
| `displayVersion` | SemVer 2.0.0 without build metadata, at most 64 bytes. Display only; never ordered against floors |
| `platform` | `windows-x64` |
| `runtimeAbi` | `{major: 1, minMinor, maxMinor}`, `minMinor ≤ maxMinor`, 0–65535 |
| `profiles` | 1–8 distinct profile IDs from the namespace |
| `compatibility` | `{minOsBuild}`, 22000–99999 |
| `channel` | `stable`, `beta` or `dev`; must equal the delegated role that signed the entry |
| `promotionOrdinal` | 1 to 2^53−1. Environment-wide monotonic channel assignment ordinal (ADR-005). Distinct from TUF role versions, commit and display version |
| `sourceCommit` | 40 lowercase hex characters: the reviewed source commit the artifact was built from |

Selection rule (before download): a target is compatible when the host profile is listed, the host's Runtime V1 minor is at least `minMinor` and the OS build is at least `minOsBuild`. The executable still negotiates Runtime V1 against its actual host before allocation. Promotion between channels reuses the same bytes with a new signed entry and a higher ordinal; it never edits the artifact.

## Bounds and change control

Records are at most 4,096 bytes and nesting depth 4, strict UTF-8, no BOM, no duplicate names. Adding a value to the namespace, a profile or a field is a contract change: steward plus consumer review, new corpus cases, and an ADR-005 amendment where trust policy changes. Values are never renamed or reused.
