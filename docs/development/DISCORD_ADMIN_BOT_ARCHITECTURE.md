# Motchi Discord Administration Bot Architecture

**Status:** Proposed architecture, not an implementation or API amendment
**Repository baseline:** 33a76e6429731d3050236afaaaae131c945f7f35
**Scope:** Python with discord.py as an administrative interaction client; Go and PostgreSQL remain the backend and authorization authority.

**Owner-required components:** An approved implementation must use Python and discord.py. This records the required component constraint; it does not approve their adoption or authorize implementation.

This document describes repository capabilities confirmed at the baseline and proposed work. It does not change Runtime V1, frozen HTTP V2, release policy, production gates, or S09. The companion [implementation backlog](DISCORD_ADMIN_BOT_BACKLOG.md) gives staged tasks and acceptance criteria.

The operator API, authorization contract, Python version/dependency pins, CI changes, and all hosting/deployment choices remain proposed and unapproved. In particular, neither CT 600 development hosting nor a production VPS is authorized by this architecture.

## 1. Decisions and boundaries

- Implement a separate Python application using discord.py application commands. It presents administrative workflows and translates them into typed calls to a Go operator API.
- Keep accounts, devices, sessions, grants, owner status, release eligibility, command authorization, mutations, audit records, and idempotency in Go/PostgreSQL. The bot has no database credentials and no direct SQL path.
- Treat Discord user identity as an input to backend authorization, not as authorization by itself. The backend resolves a stable Discord user ID, checks current guild membership and roles with its own configured Discord provider, and evaluates the configured policy for each operation. The bot's local command checks are only an early user experience filter.
- The bot cannot sign TUF metadata, create or access signing keys, edit release inventory, activate a release, bypass signed approval, publish a channel assignment, or authorize distribution.
- Use only private/ephemeral Discord responses for account or device details. Never expose raw HWID, tokens, credentials, or support evidence in a Discord message.
- Treat the bot as an untrusted adapter at the API boundary. Do not let a caller-supplied actor ID alone prove who invoked an action. The service must bind an authenticated interaction/action grant to the actor, command scope, target, expiry, and one-time request ID. Choose and independently review the exact actor-proof and workload-authentication mechanism before implementation.

## 2. Confirmed repository capabilities

The following are present in the baseline. Their existence does not imply that they are safe or usable by a Discord bot as-is.

| Capability | Confirmed interface or implementation | Bot consequence |
| --- | --- | --- |
| Go service with PostgreSQL persistence | service package, PostgreSQL adapters and versioned migrations | Keep Go/PostgreSQL as the only state authority. |
| Discord login and membership | V2 browser OAuth/PKCE flow; Go exchanges authorization code, fetches Discord identity and queries configured guild membership and roles through the REST-only bot token | The service already performs server-side identity and role refresh. Bot Gateway identity is not a replacement for this provider. |
| Role-to-channel grants | Customer gets Stable; Beta Tester gets Stable and Beta; Developer and Admin get all three channels. Admin is a separate grant bit checked for current admin operations. | Admin role is not equivalent to product owner. Bot-local role checks never grant permission. |
| Account/device admin | Frozen HTTP V2 supports GET device list, POST HWID reset, POST device revoke, and POST account disable under /v2/admin/accounts/{discordId}/... with an operator V2 access bearer and current Admin grant. | These operations exist, but the bot has no suitable service credential or actor-bound endpoint. Do not reuse a person's access bearer as a bot credential. |
| HWID reset safeguards | Existing service reset path requires a current admin grant and a verified, expiring support decision bound to the target device generation; reset and audit are committed together. | Bot may collect a support request and display status after approval. It must not bypass or fabricate the support decision. |
| Device/session state | V2 stores Discord accounts, device key/binding state, access/refresh token state, expiries, revocation and account/device epochs. A current-session revoke route exists. Account/device revoke and account disable invalidate affected credentials. | No administrative session inventory or targeted session-revoke route currently exists. Do not expose one in the first bot release. |
| Durable audit | Privileged inspection and mutation, entitlement changes, session lifecycle and release activation have bounded audit records. PostgreSQL V2 audit is append-only/hash-linked with checkpoints and an independent denial journal/reconciliation path. Audit events record time, request ID, pseudonymous actor/subject, action, outcome and bounded reason; release events include release identity fields. | Existing audit is a write-side record, not a query API. It does not provide a bot-facing audit search endpoint. |
| Release activation | SignedInventory.Activate validates an immutable signed inventory and records release.activate; repository authoring and signing interfaces are release-tooling concerns. | No HTTP release status, candidate, approval, promotion or audit-read route exists. The bot must not call local activation or authoring interfaces. |
| Frozen HTTP V2 admin API | contracts/http/openapi-v2.json and HTTP_V2.md define the four account/device routes. These contract files are frozen for this assignment. | Use them as evidence only. Add bot APIs through a new steward-approved contract, not edits to V2. |
| Existing CI | .github/workflows/ci.yml exists; no Python bot package or Python dependency manifest is present at this baseline. | Python lock, lint, type, unit and dependency checks are new CI work. |

Useful source references: service/http.go, service/v2_http.go, service/v2_protected.go, service/admin.go, service/discord_provider.go, service/v2_grants.go, service/discord_store.go, service/audit.go, service/postgres_v2.go, service/inventory.go, contracts/http/HTTP_V2.md, contracts/http/openapi-v2.json, and docs/architecture/decisions/ADR-005-release.md.

## 3. Proposed package structure

Place the future implementation in tools/discord-admin-bot. Keep the bot client, backend client and policy presentation separate.

    tools/discord-admin-bot/
      pyproject.toml
      uv.lock
      README.md
      src/motchi_admin_bot/
        __init__.py
        app.py                 process startup, signals, bounded shutdown
        config.py              validated non-secret configuration and secret references
        commands/
          account.py           device inspection/revoke/disable workflows
          support.py           support request and reviewed-reset workflow
          release.py           read-only status and approval-request UX
          common.py             scope, confirmation, ephemeral-response helpers
        backend/
          client.py            async HTTPS client, deadlines, request ID/idempotency
          models.py            strict typed request/response/error models
          errors.py            sanitized API error mapping
        policy/
          command_catalog.py    command metadata and user-facing scope labels
        telemetry.py           redacted structured logs and metrics
      tests/
        unit/
        contract/
        integration/
          fakes.py             fake interactions and synthetic backend
      .env.example             names and dummy placeholders only

The package does not import service internals, PostgreSQL libraries, release signing libraries, or local filesystem release inventories. Backend models come from the approved admin API schema or generated client, never from hand-maintained assumptions about a frozen or proposed wire format.

## 4. Command inventory

Names below are proposed command families, not existing Discord registrations. Register commands to the approved guild only, disable DMs, require an approved private support context for sensitive workflows, and send sensitive results ephemerally.

| Command | Intended access | Current backend support | Planned behavior |
| --- | --- | --- | --- |
| /admin help | Any guild member | None needed | Show command descriptions and direct users to the approved support process. |
| /admin whoami | Any guild member | Existing /v2/me describes the signed-in game session, not a Discord command identity endpoint | Show only the invoking Discord ID and whether the backend recognizes the account/admin grant. New API needed; no role claims sourced from bot cache. |
| /account devices user | Admin, backend-checked | GET /v2/admin/accounts/{discordId}/devices exists for Admin bearer | Return opaque device ID, registered boolean, revoked state, and timestamp. Never return HWID material. Requires new bot-authenticated API. |
| /account device revoke user reason | Admin, backend-checked and confirmed | POST /v2/admin/accounts/{discordId}/devices/revoke exists for Admin bearer | Revoke the target's registered device and related sessions per service transaction. Requires new API, idempotency and audit linkage. |
| /account disable user reason | Admin, backend-checked and strongly confirmed | POST /v2/admin/accounts/{discordId}/disable exists for Admin bearer | Disable account and invalidate credentials. Requires new API, idempotency, audit linkage and recovery/appeal policy. |
| /support request user reason | Support staff, backend-checked | No bot workflow; support-decision verifier exists for reset | Create a private, bounded case/request. New contract and persistence lifecycle needed. |
| /support hwid-reset case | Admin plus valid support decision | Existing reset requires a verified support decision, generation binding and a current Admin bearer | Execute only after the backend verifies the case decision and target generation atomically. No direct reset based on bot confirmation. New API needed. |
| /release status channel | Owner or release operator according to approved read policy | No HTTP read API | Read signed assignment identity, ordinal, role version and current activation state. New API needed. Never infer release state from Discord messages or bot cache. |
| /release request-promotion channel candidate reason | Eligible operator; backend policy decides | No HTTP candidate/promotion API | Submit a request for the release workflow. It does not sign, publish, activate or grant eligibility. New API and owner-approved workflow needed. |
| /release approve-promotion request | Owner only, backend verified | No owner claim or HTTP release approval API | Record an explicit approval against an exact candidate digest and evidence digest. Approval is not signing, publication, activation, or distribution authorization. New API, owner identity policy and independent release workflow review required. |
| /audit lookup request-id | Owner or auditor under scoped policy | Durable write-side audit exists; no read API | Return a narrowly filtered, redacted record by request ID. New read API, purpose/retention/access contract and audit-view audit event required. |

The initial implementation should ship only after the new API is approved and should start with read-only commands. Do not include an admin command for arbitrary session enumeration, grant editing, account creation, signing, channel publication, or production distribution in this plan.

## 5. Backend API dependencies and authorization split

### Existing APIs and their limits

The four current /v2/admin routes require the active operator V2 access bearer. Their authorization uses current Discord membership/role checks; the API does not authenticate a bot workload or bind a Discord interaction actor to a request. The current OpenAPI contract marks the routes for the Admin role. These details make the endpoints unsuitable for direct use by a standalone bot without a new, reviewed authentication and delegation model.

The session current revoke endpoint is self-service. There is no admin session listing/revocation API, no audit query API, and no HTTP release administration API. Database tables and Go package interfaces are internal and are not an API.

### Proposed new contract

Create a separate versioned operator API contract under contracts/http/admin-v1 only after the HTTP contract steward, backend owner, bot consumer and security reviewer agree on threat model, wire format, compatibility and synthetic golden fixtures. This assignment proposes no route or schema as frozen.

Candidate contract operations:

- Resolve the current operator's backend identity, effective admin/owner scopes, and guild membership state.
- Read account/device projections needed by listed commands.
- Submit device revoke, disable, and support-case operations with reason category, confirmation, actor binding, idempotency key and request correlation.
- Read an allowlisted audit projection by opaque request ID.
- Read signed release status and create/approve a promotion request tied to exact immutable candidate, assignment and evidence digests, without signing or publishing.
- Return the service request ID and a bounded typed result for every accepted or denied operation.

Use TLS with a bot workload identity narrowly scoped to the operator API, plus a short-lived, single-use, backend-issued action grant bound to the Discord actor, command, target, expiry, and idempotency key. Backend authorization must check current membership and role itself; owner-only calls also check an explicit backend owner policy and require step-up confirmation. The bot's config, decorators, cached Discord roles, or client secret alone are never sufficient authorization. The bot forwards only the minimal actor and action envelope. No credentials that authorize ordinary game clients or all service administration are stored in the bot.

The contract must define actor-proof provenance so a compromised or buggy bot cannot simply substitute another user's Discord ID. Prefer a service-issued OAuth-bound, one-time interaction grant that is bound to the initiating Discord account and exact action. Document its anti-replay, expiry, revocation, guild, command and target binding. If the owner decides to trust the bot process as an identity proxy instead, record that reduced assurance explicitly and require an independent review before approving mutating commands.

For each mutation, use an idempotency key derived from the Discord interaction ID under a documented namespace; the backend must persist the result, reject reuse with different input, and provide safe status recovery for ambiguous timeout. The bot must not automatically retry a mutation after an uncertain response unless the same idempotency key is supported and the backend confirms the recorded result. Keep request ID separate from idempotency key and pass through the backend's response request ID.

### Owner-only release administration

Repository release policy says only the owner promotes and publishes Beta or Stable; this remains true. The proposed bot owner scope is not the existing Admin role. Define the owner as an explicit backend-controlled stable Discord user identity or approved owner group, with break-glass/recovery procedures and change audit. Do not let a bot environment variable or Discord role cache define or change the owner.

Owner release actions, if approved, are limited to viewing verified status and recording an approval/request against exact digests in the release workflow. Backend checks current owner policy, current role/membership if required, candidate eligibility, required CI/review evidence, exact artifact/evidence hashes, channel and promotion ordinal, expiry and replay protection. The owner action must be explicit, confirmed privately, and durably audited. Signing keys remain offline or in a separately governed release system; the bot receives neither key material nor signer credentials. Existing Stable/Beta owner gates, independent review, exact-artifact checks and S14 production authorization remain unchanged. The bot cannot authorize a production distribution.

## 6. Audit, validation, errors and rate handling

### Audit

Keep durable audit writes in the backend transaction with each protected read/mutation as applicable. Add a bot interaction correlation ID and the backend request ID; record canonical actor/subject IDs only as permitted by the approved retention and privacy policy, otherwise store stable pseudonyms with a controlled owner-only resolution path. Record action, outcome, bounded reason category, timestamp, target type, idempotency result, and release digests for release approval requests. Never log interaction tokens, bot token, OAuth data, API authorization headers, raw HWID, full command options, private support transcript, or arbitrary free-form reason. Store a short reason category and a sanitized note only if policy approves. Do not treat Discord channel messages as the system of record. Audit read access itself.

The existing V2 audit is durable, immutable/hash-linked and already records privileged admin and release activation events. It does not define the new bot envelope, owner approval, audit query, or command idempotency. Those are contract and backend changes, not Bot-only fixes.

### Validation and error handling

- Define strict command argument bounds before any backend call: canonical decimal Discord snowflake, allowlisted channel/action, bounded reason categories, opaque candidate/request IDs, and no path or SQL fragments. Confirm target and destructive action in a private interaction step.
- Validate again in Go. Never rely on Python validation for identity, authorization, entitlement, current release inventory, signatures, or policy.
- Map frozen API statuses to safe messages: 400/404 validation or absent target, 401 reauthentication, 403 forbidden, 429 rate limited, 503 service busy/unavailable; treat unknown status, malformed schema and TLS/certificate errors as generic failures. Include backend request ID when available, not sensitive response bodies.
- For a write timeout, report that the result is unknown and provide a request-status lookup when the new contract supports it. Do not claim failure or success and do not resubmit with a new key.
- Use bounded response/body sizes, strict JSON parsing, per-call deadlines, cancellation, connection pooling with TLS verification, and no redirect following for credentialed API calls.
- Translate discord.py check, HTTP, serialization and backend exceptions at one centralized boundary. Keep stack traces only in redacted operational logs.

### Rate limits and Discord lifecycle

Acknowledge every slash-command interaction promptly; defer an interaction before any network call that could exceed Discord's initial response deadline. Then use an ephemeral original response or follow-up for sensitive results. Keep the work deadline shorter than the Discord interaction token lifetime, and if the interaction expires, never fall back to a public channel message. Bound concurrent backend calls with semaphores and per-command timeouts.

Respect Discord 429 retry metadata and discord.py's own REST rate-limit handling. Do not busy-loop or sleep while holding a worker slot. If the retry window exceeds the interaction deadline, answer with a generic retry-later message and retain no interaction token for background delivery. Apply a local per-actor command throttle as a usability control while Go enforces authoritative per-actor, per-target and global quotas. Treat backend 429 Retry-After as an instruction to return a bounded retry message, not as permission to queue unbounded work.

At the current Discord interactions documentation, the initial response is required within 3 seconds and interaction tokens are valid for 15 minutes. Pin the Discord API/library compatibility tested by implementation and recheck these values against the official docs during implementation: [Discord interactions: receiving and responding](https://discord.com/developers/docs/interactions/receiving-and-responding), [discord.py interaction API](https://discordpy.readthedocs.io/en/stable/interactions/api.html).

## 7. Configuration, secrets and deployment

Configuration contains non-secret guild/application IDs, approved command guild, API origin, TLS settings, timeouts, concurrency bounds, and telemetry policy. Validate required values at process start and fail closed on invalid/missing values. Never allow interaction input to select an API origin.

Store Discord bot token, backend workload credential/private key, and any local decryption material in the vetted secret manager of the target environment; expose only secret references to deployment configuration. Do not place secrets in source, pyproject files, .env.example beyond dummy placeholders, command options, logs, dumps, test snapshots, or CI artifacts. Keep bot token rotation and backend workload identity rotation independent from Discord OAuth application secrets owned by the Go service. Use least Discord application permissions and only required intents; do not request privileged message-content access for slash commands.

Local development uses a fake Discord application adapter and local fake Go HTTP service with synthetic data. No real Discord login/server, bot credentials, production API, CT 600 or live database. For permitted later development on CT600, require separate owner approval, a disposable development service/database, distinct development Discord application/guild and credentials, network allowlists, TLS, service identity, resource quotas, monitoring, backups and a rollback drill. Keep it isolated from the existing CT 600 research service and Funnel. A separate production VPS is a future decision, not a deployment target of this assignment; require OD-02 hosting/domain/OS/database approval, independent secrets, TLS and ingress, least-privilege service account, private PostgreSQL network, network egress limited to Discord and the approved Go API, firewall/patching, monitoring, backups/restore, incident response, owner access review and staged deploy/recovery evidence. Do not copy CT600 credentials or data to that VPS.

## 8. Dependency and CI requirements

- Pin the supported Python minor and exact dependency graph with a checked-in lock (proposed uv with uv.lock); pin discord.py and the async HTTP client to reviewed versions. Keep runtime dependencies minimal.
- Pin CI actions to full commit SHAs and Python toolchain images/builds to approved versions or digests. PR CI has no deployment or Discord/backend secrets.
- Add a dedicated Python job to the existing CI workflow after implementation: locked install, formatting/lint, type checks, unit/contract tests, dependency/license/SBOM inventory, vulnerability scan and secret scan. Make the job a required named aggregate check once the CI owner approves it.
- Run tests only with synthetic Discord IDs, fake bearer values, stub HTTP, mock interactions, and disposable local fixtures. Test that production origins and real credentials are rejected. Keep fake data/test helpers outside shipping deployment and packaging.
- Do not let bot CI or the bot runtime access TUF signing roles, release inventory paths, production credentials, PostgreSQL or protected release jobs.

## 9. Approval boundaries and open decisions

This document does not approve the new contract or deployment. Before mutating command implementation, the owner and API/security reviewers must settle:

1. Stable owner identity, owner succession and recovery, backend owner policy source, and any required step-up.
2. Bot-to-backend workload authentication and a non-spoofable actor binding for gateway interactions; selected action-grant lifetime/scope and interaction idempotency/recovery.
3. Which existing Admin-role members may use account/device commands; whether support staff is a separate role; and confirmation/reason-category policy.
4. Support ticket system of record, legitimacy review and verified support decision issuer/consumer path.
5. Owner-only release read/request/approval command scope and which backend/release service owns the approval record; no bot key access.
6. Audit actor representation, audit read access, retention/privacy, request-ID visibility and redaction.
7. Approved API version/schema steward and compatibility policy for admin-v1; accepted limits and per-command quotas.
8. CT600 development approval and ownership; separate production VPS provider, domain, OS, isolation, operator access, RPO/RTO and budget under OD-02.
9. Python version, lock manager, CI tooling and dependency update/review cadence.
10. Whether bot hosting is allowed at all given the unresolved production hosting decision and existing CT600 separation requirements.

## 10. Blockers and status

- Architecture status: proposed, complete for planning review.
- Existing API compatibility: insufficient for direct bot mutation; new approved admin contract required.
- Mutating commands: blocked until actor binding, workload identity, API contract, authorization and audit semantics are approved.
- Release administration: read API and approval workflow absent; owner-only actions remain blocked pending release workflow contract and independent review. Bot signing and publication remain out of scope.
- Deployment: CT600 access is prohibited in this assignment; production VPS is unselected under OD-02.
- Production and distribution gates: unchanged; still governed by the existing plan and owner decisions.
