# Startup contract V1 (transport-neutral)

**Version** · 1.0, frozen by S00 on 2026-11-29 for the owned standalone development and QA lane. **Steward** · S00 with security review. **Bindings** · [standalone pipe binding](PIPE_V1.md) (development/QA only). **Machine-readable copy** · [`startup-v1.json`](startup-v1.json). **C identifiers** · [`include/motchi/startup_v1.h`](include/motchi/startup_v1.h). **Sources** · [architecture startup](../../docs/architecture/ARCHITECTURE.md#standalone-startup-and-state-transitions), [ADR-004](../../docs/architecture/decisions/ADR-004-loader.md), [ADR-007](../../docs/architecture/decisions/ADR-007-startup.md), [threat model](../../docs/security/THREAT_MODEL.md).

This contract defines provisioning states, data, generations, cancellation and typed errors between a **controller** (the startup UI controller) and a **provider** (whatever performs authentication, metadata verification, download and artifact verification). It names no pipe handle, process identifier, file path, storage location or network transport, so the same semantics can bind to a future approved transport. The standalone shell, Go helper and owned executable remain development/QA defaults. Nothing here freezes a production process, installation, persistence or startup decision (OD-01, OD-08, OD-12).

## Roles and ownership

| Role | Owns | Never does |
| --- | --- | --- |
| Controller | UI state, generations, the cancel decision, the launch of the fixed verified target and the `Starting`/`Ready` transitions. | Network access, release verification, token handling, choosing an executable path from provider data. |
| Provider | The single client-side HTTPS owner, session tokens, signed metadata verification, transfer, artifact verification and private staging. | Launching anything, holding UI state, returning tokens or free-form text. |

Credentials travel controller → provider once per `submit_credentials`. The controller clears its owned buffers after the request is encoded. The provider returns displayable entitlements, never tokens.

## States

| ID | State | Owner | Async | Meaning |
| --- | --- | --- | --- | --- |
| 1 | `SignedOut` | Controller | No | No session. Credential form shown. |
| 2 | `Authenticating` | Controller | Yes | Credentials submitted. Waiting for entitlements or failure. |
| 3 | `SelectBuild` | Controller | No | Session valid. Authorized channels shown. |
| 4 | `VerifyMetadata` | Provider | Yes | One verified signed-metadata refresh and compatible target selection. |
| 5 | `Download` | Provider | Yes | Exact authorized bytes are transferred into private staging. |
| 6 | `VerifyArtifact` | Provider | Yes | Exact size and SHA-256 against the verified target, staging commit. |
| 7 | `Starting` | Controller | Yes | Controller re-verifies identity and digest, then starts the fixed target and waits for runtime readiness. |
| 8 | `Ready` | Controller | No | Runtime acknowledged readiness for this generation. Startup window closes, provider retires secrets. |
| 9 | `Cancelling` | Controller | Yes | Cancel requested. Waiting for provider acknowledgement or a bounded cleanup deadline. |
| 10 | `Failed` | Controller | No | A typed error ended the operation. Retry or sign out. |

Every asynchronous state has a `cancel` edge to `Cancelling` and a `failure` edge to `Failed`. The full transition table is in [`startup-v1.json`](startup-v1.json) and is checked by `tests/contract/startup`. A transition not in the table is a protocol violation.

## Generations

- A **generation** identifies one asynchronous operation. The controller allocates generations, strictly increasing from 1 within a controller lifetime. `submit_credentials` and `select_build` always start a new generation. Retry starts a fresh generation and repeats every current check (authorization, metadata, compatibility, rollback floors, digest).
- Every provider message carries the generation it belongs to. A message for an older generation, or for the current generation after its operation completed or was cancelled, is **late** and is dropped without effect. A message for a generation the controller never started is a protocol violation.
- A generation has exactly one terminal outcome: success (`authenticated` or `artifact_verified`), `failure`, or `cancel_complete`. A second success for the same generation is a protocol violation and must never produce a second launch.

## Cancellation

- `cancel` applies to the current generation. Before readiness it prevents publication even if readiness races with the cancel: a handoff that arrives after `cancel` is dropped and never launched.
- The provider stops requests and job work, revokes an unused session best-effort under a short independent deadline, clears it regardless, deletes temporary staging and acknowledges with `cancel_complete`.
- The controller leaves `Cancelling` on acknowledgement or after its bounded cleanup deadline (then `Failed` with `cancelled`). Close follows the same path. A child that exceeds its startup deadline is stopped as a Motchi-owned process. Nothing here ever kills a game, unmaps active code or terminates a host thread.

## Data

| Datum | Direction | Rules |
| --- | --- | --- |
| Credentials | Controller → provider | Username matches `[a-z0-9][a-z0-9._-]{0,63}`. Password is 1–1,024 bytes of strict UTF-8. Never logged, persisted, placed in argv, environment or files. Owned buffers are wiped after use on both sides. |
| Entitlements | Provider → controller | 0–3 distinct channels from `stable` (1), `beta` (2), `dev` (3), ascending. Display data only. The service rechecks the grant on every protected request. |
| Selection | Controller → provider | One channel from the current entitlements. |
| Progress | Provider → controller | Stage (`VerifyMetadata`, `Download`, `VerifyArtifact`), bytes done and bytes total (0 = unknown). Monotonic within a stage, total fixed once known, done ≤ total. |
| Handoff | Provider → controller | Profile ID (1 = standalone development), channel, exact artifact byte length (1 to 134,217,728), SHA-256, a 16-byte single-use nonce and a validity period of 1–60,000 ms. No path, handle or URL. The controller derives the staged location from its own fixed root and the digest, re-verifies identity and digest before execution and treats an expired, consumed or cancelled handoff as void. |
| Error | Provider → controller | A typed code from the table below, its retryable flag, the state in which it occurred and an optional 16-byte correlation ID (server request ID, or zero). No free-form text, URL, path, token, username or server message. |

## Typed errors

Codes are fixed and never renumbered. `category = code / 100`. The retryable flag is fixed per code and must match this table.

| Code | Name | Retryable | Code | Name | Retryable |
| --- | --- | --- | --- | --- | --- |
| 101 | `protocol_violation` | no | 602 | `service_unavailable` | yes |
| 102 | `version_unsupported` | no | 603 | `unexpected_status` | no |
| 201 | `invalid_input` | no | 701 | `metadata_invalid` | no |
| 301 | `authentication_failed` | yes | 702 | `metadata_expired` | no |
| 302 | `session_expired` | yes | 703 | `rollback_detected` | no |
| 401 | `not_entitled` | no | 704 | `no_compatible_target` | no |
| 402 | `entitlement_withdrawn` | no | 801 | `artifact_size_mismatch` | yes |
| 501 | `network_unreachable` | yes | 802 | `artifact_digest_mismatch` | yes |
| 502 | `tls_identity` | no | 803 | `staging_failed` | yes |
| 503 | `network_timeout` | yes | 901 | `cancelled` | yes |
| 504 | `redirect_refused` | no | 902 | `already_running` | no |
| 505 | `response_too_large` | no | 903 | `start_failed` | yes |
| 506 | `truncated_response` | yes | 904 | `readiness_timeout` | yes |
| 601 | `rate_limited` | yes | 1001 | `internal` | no |

`authentication_failed` covers wrong password, unknown and disabled accounts alike. A trust or integrity failure (7xx, 8xx) never unlocks cached bytes or a fallback. Retry of a retryable error is always a fresh generation with fresh online checks.

## Bindings and versioning

A binding maps these semantics to bytes and must preserve every rule above. The only V1 binding is the [standalone pipe binding](PIPE_V1.md). Adding a state, error code or datum is a minor change that both sides negotiate before use. Renumbering or changing meaning is a new major and requires an ADR amendment, consumer review (S06, S08) and new golden fixtures.
