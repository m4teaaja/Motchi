# Service HTTP v1 contract and compatibility rules

**Version** · 1.0.0, frozen by S00 on 2026-11-29 from [ADR-006](../../docs/architecture/decisions/ADR-006-backend.md). **Steward** · S00 with the service owner (S07). **Files** · [`openapi-v1.json`](openapi-v1.json), [`error-v1.schema.json`](error-v1.schema.json), [`fixtures/`](fixtures/). **Consumers** · S06 provider (client) and S07 service. The startup UI never sees HTTP data; it receives sanitized results through the [startup contract](../startup/STARTUP_V1.md).

This is a data contract. It names no origin, credential, database or deployment. Production exposure, identity provider and visibility policy remain owner-gated (OD-02, OD-03, OD-04).

## Routes

| Method and path | Auth | Success | Notes |
| --- | --- | --- | --- |
| `POST /v1/sessions` | none | `201` `Session` | Body exactly `{username, password}`, at most 16 KiB. Validation and the size bound run before any password work. Wrong password, unknown and disabled accounts all return `401 invalid_credentials`. |
| `DELETE /v1/sessions/current` | bearer | `204` | Revokes the presented session. |
| `GET /v1/me` | bearer | `200` `Me` | Current alias, current entitlements and expiry. |
| `GET /v1/releases/metadata/{resource}` | bearer | `200` exact signed TUF bytes | `timestamp.json` or `<version>.<role>.json` for `root`, `snapshot`, `targets`, `stable`, `beta`, `dev`. At most 1 MiB. Broad signed-catalog visibility to valid sessions is the pending OD-04 default. |
| `GET /v1/releases/targets/{target}` | bearer | `200` exact bytes | `<sha256>.<name>` consistent-snapshot target name. Every request rechecks the current channel grant and the active immutable target snapshot. A denied request sends zero artifact bytes. |
| `GET /livez`, `GET /readyz` | internal listener only | `200` / `503` | Not routed through public ingress. Listed under `x-motchi-internal-paths`. |

Remembered-session rotation is not part of v1 (OD-05 default off). An operator boundary exists but is outside this public contract.

## Common rules

- HTTPS only, one approved origin per environment, no redirects (clients treat any `3xx` as `redirect_refused`), no proxies in the client, no range requests, no transfer or content encoding of API bodies.
- Paths are exact and case-sensitive. Reject query strings, percent escapes, encoded separators, dot or empty segments, backslashes and non-ASCII at the first layer that sees the raw target. Request line at most 256 bytes, headers at most 16 KiB and 64 fields, enforced before authentication (`431 headers_too_large`).
- Exactly one `Authorization: Bearer <token>` header on protected routes. Duplicate or combined credentials are `400 invalid_request`. A missing or invalid session is `401 unauthenticated` with `WWW-Authenticate: Bearer`.
- Every response carries `X-Request-ID` (32 lowercase hex, server-generated), `Cache-Control: no-store` and `X-Content-Type-Options: nosniff`. `429` and `503` carry `Retry-After` in seconds (1–3,600).
- JSON is strict UTF-8 without BOM, duplicate names or trailing content, depth at most 12. Objects are closed (`additionalProperties: false`). Error bodies are at most 1 KiB, other JSON responses at most 4 KiB.
- Tokens are opaque 256-bit random values (43 base64url characters), stored by digest only, never logged, never placed in URLs. Raw passwords, tokens, header bodies and absolute paths stay out of diagnostics.

## Errors

The error body is exactly `{"error": <code>, "requestId": <id>}` where `requestId` equals the `X-Request-ID` header. No artifact bytes accompany an error. If a byte stream fails after headers, the server aborts it and the client rejects the incomplete body.

| Status | `error` | Status | `error` |
| --- | --- | --- | --- |
| 400 | `invalid_request` | 413 | `request_too_large` |
| 401 | `invalid_credentials` (login) / `unauthenticated` (protected) | 415 | `unsupported_media_type` |
| 403 | `forbidden` | 429 | `rate_limited` |
| 404 | `not_found` | 431 | `headers_too_large` |
| 405 | `method_not_allowed` (with `Allow`) | 500 | `internal_error` |
| | | 503 | `not_ready` |

The provider maps these to startup error codes: `invalid_credentials` → `authentication_failed`, `unauthenticated` → `session_expired`, `forbidden` → `not_entitled`, `rate_limited` → `rate_limited`, `not_ready` → `service_unavailable`, any other status → `unexpected_status`. Server error strings never reach the UI.

## Compatibility

- `/v1` is additive only for **new routes** and **new optional request fields that servers ignore when absent**. Response objects are closed: adding, removing or retyping a response field, adding an error code or changing a status mapping is a v2 change.
- A client that receives an unknown `error` value treats it as `unexpected_status` and fails closed. A server receiving an unknown request field rejects it with `400 invalid_request`.
- Limits may be tightened by the service only with a coordinated client release; they are never loosened without an ADR-006 amendment and Q09 re-qualification.
- Any change follows the contract change process: steward plus S06/S07 review, updated fixtures and contract tests (`go test ./tests/contract/http/...`).
