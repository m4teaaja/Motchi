# Offline TUF authoring for isolated QA

This package builds the existing Motchi TUF graph from exact runtime bytes,
frozen compatibility metadata, a signed assignment companion and the matching
CI evidence record. It uses `go-tuf` and the existing Runtime V1, target custom,
assignment and evidence schemas. It does not add a role, key, schema, transport,
service route, runtime dependency or publication destination.

## Authoring API

`repository.Author.Create` accepts the already enrolled root bytes, role
signers, exact artifact/evidence bytes, current role versions, a reserved
promotion ordinal and channel applicability expiry. The resulting `Export`
contains only public metadata and payloads. Its `Package(channel)` result maps
directly to the fields S07 already accepts in `service.ReleaseInput`: channel,
target name, `tuf.Bundle`, assignment bytes, evidence bytes and target bytes.
S07 remains responsible for complete evidence and inventory verification.

The root is an input and is never changed or signed by the authoring operation.
Top-level timestamp, snapshot and targets signers must match the enrolled root.
The existing terminating Stable, Beta and Dev delegations are authored under
the top-level targets role, with distinct Ed25519 keys. All role signatures are
produced through `signature.Signer`, so an offline caller can keep key custody
in its HSM, KMS or approved secret control.

The authoring call rejects non-local/non-test environments, expired inputs,
invalid profiles, malformed role keys, duplicate channels or ordinals, lower
metadata versions and promotion ordinals that do not advance the prior signed
export. Same-ordinal freshness renewal is intentionally unsupported by this
QA authoring operation; TUF role-expiry and exact bytes remain signed and
verified. The current root must be the same as the prior export. Root rotation
is outside this tool's scope.

`ApprovalGate` receives the exact target digest/length, evidence digest,
environment, channel and ordinal. Dev requires an automation approval. Beta and
Stable require an owner approval returned by the injected gate; plain request
fields cannot claim that role. The CLI is deliberately narrower: it authors
test-environment Dev only. It has no production mode, Beta/Stable switch,
network client, deployment command or channel publisher.

## QA CLI

Build/run with the pinned Go toolchain:

```powershell
go run ./release/repository/cmd/motchi-release-qa keygen -out out/release-qa/keys
go run ./release/repository/cmd/motchi-release-qa author `
  -keys out/release-qa/keys `
  -bootstrap `
  -artifact out/build/windows-msvc-ci/bin/motchi_standalone.exe `
  -evidence out/verified-evidence.json `
  -source-commit <full-source-sha> `
  -display-version 0.1.0-dev.1 -version 1 -ordinal 1 `
  -expires 2026-12-03T12:00:00Z `
  -applicability-expires 2026-12-03T11:00:00Z `
  -abi-min-minor 0 -abi-max-minor 65535 `
  -approval-reference qa-run:123 `
  -out out/release-qa/repository
```

The evidence input must be the real accepted record for those exact bytes,
including the CI gate and Q01/Q12 artifact results. The example values are
syntax only and do not claim a passing run. The signer hashes the files and
validates the signed TUF graph before it can write the export. `inventory-v1.json`
indexes `root.json`, versioned metadata, exact target bytes, per-channel
assignment companions and evidence by path, SHA-256 and length. `repository.Load`
rejects path traversal, missing files, digest/length drift and schema changes;
the service independently re-verifies every signed record when activating.
Offline authoring checks the evidence schema and exact-byte binding; it does
not authenticate a GitHub run or execute Q01/Q12. The operator must supply
already reviewed evidence. The S09a fixture records are test-only and are not
release evidence.

The `keygen` output is disposable QA trust. The private key files are written
beside `root.json` with owner-only permissions where supported. They are never
copied into the export and must stay in ignored local output or a separate
operator-controlled location. Do not use these keys to qualify, authorize or
publish production artifacts. A TUF-valid QA export is not a release approval.

`-bootstrap` is mandatory for the first publication under a QA root. Before
writing the export, the CLI creates an owner-only `bootstrap-v1.json` marker in
the protected key directory. It binds that root to the exact artifact/evidence
hashes, role versions, ordinal and output path; a later bootstrap with a new
request or destination is rejected. If an interruption occurs after recording
the intent but before the export appears, the exact same request may retry to
the same destination. Once an export exists, use it as
`-previous <prior-export-directory>` for every subsequent authoring run. The
author verifies the previous export's file hashes, enrolled-root identity and
TUF signatures before enforcing higher top-level/channel metadata versions
and a strictly higher promotion ordinal. A corrupt or incomplete marker fails
closed; start a fresh disposable root instead of deleting/resetting the marker.
The same-ordinal freshness-only renewal path described by ADR-005 is not
implemented by this CLI; a repeat publication with the same or lower ordinal
is rejected.

Before loading private keys, the CLI reapplies and verifies a current-user-only
directory ACL (Windows) or owner-only mode bits (Unix). It fails closed if that
check cannot be completed. Use a fresh key directory outside tracked source
paths; workspace-local key output must be under ignored `out/`.

The closed `inventory-v1.json` shape is:

```json
{
  "schema": 1,
  "kind": "motchi-qa-release-inventory",
  "environment": "test",
  "authoredAt": "2026-12-02T12:00:00Z",
  "profile": "standalone-dev-windows-x64",
  "osBuild": 22000,
  "abiMajor": 1,
  "abiMinor": 0,
  "versions": {"timestamp": 1, "snapshot": 1, "targets": 1},
  "root": {"path": "root.json", "sha256": "<64 lowercase hex>", "length": 1},
  "timestamp": {"path": "metadata/timestamp.json", "sha256": "<64 lowercase hex>", "length": 1},
  "snapshot": {"path": "metadata/1.snapshot.json", "sha256": "<64 lowercase hex>", "length": 1},
  "targets": {"path": "metadata/1.targets.json", "sha256": "<64 lowercase hex>", "length": 1},
  "channels": [
    {
      "channel": "dev",
      "roleVersion": 1,
      "promotionOrdinal": 1,
      "channelMetadata": {"path": "metadata/1.dev.json", "sha256": "<64 lowercase hex>", "length": 1},
      "target": {"path": "targets/<sha>.motchi-standalone-windows-x64.exe", "sha256": "<64 lowercase hex>", "length": 1},
      "assignment": {"path": "assignments/dev/<target>.assignment.json", "sha256": "<64 lowercase hex>", "length": 1},
      "evidence": {"path": "evidence/<sha>.json", "sha256": "<64 lowercase hex>", "length": 1},
      "metadata": {
        "root": "root.json",
        "timestamp": "metadata/timestamp.json",
        "snapshot": "metadata/1.snapshot.json",
        "targets": "metadata/1.targets.json",
        "channel": "metadata/1.dev.json"
      }
    }
  ]
}
```

Every file record is checked against exact bytes before returning a package. All
paths are relative forward-slash paths with no parent components. S07 maps each
channel row to its existing `ReleaseInput`; it still verifies the TUF chain,
assignment/evidence bindings and target bytes.

## Contract baseline

The output reuses the already frozen `contracts/artifact` and
`contracts/compatibility` schemas and their valid/invalid corpora byte-for-byte.
No contract fixture, version or allowed-value set is changed here. The runtime
entry remains `channel/<sha256>.motchi-standalone-windows-x64.exe`; its companion
is the already specified `.assignment.json` target with the authenticated
`custom.motchi` descriptor. No new target request is introduced.
