# Discord Administration Bot Implementation Backlog

**Status:** Proposed; no implementation authorized by this document
**Baseline reviewed:** 33a76e6429731d3050236afaaaae131c945f7f35
**Companion:** [Architecture](DISCORD_ADMIN_BOT_ARCHITECTURE.md)

**Owner-required components:** An approved implementation must use Python and discord.py. This backlog does not approve implementation; API, version/lock, CI and deployment decisions remain open for owner and steward review.

This backlog starts only after the owner accepts the architecture and assigns contract ownership. Every stage uses mock Discord interactions and synthetic data until a separately approved isolated environment exists. Do not access CT600, live Discord, production services, release signing infrastructure, or a real database as part of this backlog by default.

## Entry gates

- Owner confirms the bot is an allowed product component and names a sponsor and maintainer.
- S00/API contract steward, Go service owner, bot consumer, and independent security reviewer agree the new operator API is distinct from frozen HTTP V2 and specify actor binding, workload identity, admin/owner scopes, idempotency, response bounds, audit and error schemas.
- Owner decides the stable owner identity and recovery, release command limits, support decision path, privacy/retention, and hosting gate.
- No owner or steward decision changes the existing release gates or S09 documentation.

## Stage 0 — Contract and threat model

**Tasks**

- Write and review an admin-v1 API proposal under the contract steward's process, including OpenAPI/schema, golden fixtures, compatibility rules and ADR amendment if policy/ABI implications require it.
- Define bot workload auth separately from operator identity; bind a one-time backend action grant to the actual Discord actor, exact command/target, guild, expiry and interaction-derived idempotency key. Define replay, rotation, outage, ambiguous timeout and revocation behavior.
- Define typed account/device projection, support case lifecycle, audit view and release status/approval data; exclude arbitrary session enumeration, direct SQL and signing material.
- Specify authorization matrices for Admin, support staff, release operator, owner and read-only auditor. Backend rechecks current Discord membership/roles; only backend policy grants owner scope.
- Define privacy fields, retention, read-audit requirements, per-actor/global limits, request correlation and safe error mapping.

**Acceptance criteria**

- Provider/consumer/security review signs the same exact contract SHA.
- Every route has bounded schemas, actor and target binding, current authorization rules, idempotency semantics, timeouts/statuses, audit semantics and negative cases.
- Golden fixtures include allowed and denied examples; a fixture never contains live IDs, credentials, real support transcripts or production key material.
- Contract tests prove no new path alters V2 or any frozen S09/release contract. Until review completes, implementation is blocked.

## Stage 1 — Python package foundation

**Tasks**

- Create tools/discord-admin-bot with pyproject.toml, a checked-in uv.lock, src layout, config validation, structured redacted logging, bounded lifecycle and async backend client.
- Define ports for a fakeable Discord interaction responder and admin API transport. Restrict command registration to the approved guild, disable DMs, and avoid message-content intent.
- Add developer setup using local fake fixtures only, .env.example placeholders and configuration validation that rejects production API origins in local/test mode.
- Add explicit backend deadlines, TLS validation, no redirects, response-size limits, semaphore bounds, typed errors, idempotency/request IDs and cancellation.

**Acceptance criteria**

- Locked dependency resolution is reproducible on clean CI.
- Process exits nonzero on missing/invalid configuration and on accidental real credentials or disallowed origin in test mode.
- Fake interaction and transport adapters can be injected without Discord network access.
- Graceful shutdown stops command admission, cancels and drains bounded requests, and does not print tokens or private command options.

## Stage 2 — Read-only commands

**Tasks**

- Implement /admin help, /admin whoami, /account devices, /release status and /audit lookup only after their approved API operations are available.
- Use ephemeral responses for protected information; expose only allowlisted field projections and exact backend request IDs.
- Add centralized status/error mapping and response formatting limits.

**Acceptance criteria**

- Mock tests cover permitted actor, non-member, stale-role, missing-scope, malformed response, wrong guild/DM, unknown API status, timeout and cancellation.
- No command exposes raw HWID, bearer or interaction token, support transcript, secret, release private metadata or unfiltered audit payload.
- No read command trusts cached roles or account labels as authorization; current role checks come from Go.
- All interactions acknowledge within Discord's current response deadline, defer bounded I/O, and use no public fallback if the response token expires.

## Stage 3 — Idempotent account and support actions

**Tasks**

- Add device revoke and account disable with private target confirmation, bounded reason categories, explicit irreversible-action warning and backend idempotency.
- Add support request/case review and HWID reset only when the backend verifier can issue/consume a one-time decision bound to account/device generation and audit it atomically.
- Add retry-after handling, request status lookup for uncertain writes, and safe duplicate interaction behavior.

**Acceptance criteria**

- Fake interaction tests prove a confirmation is bound to actor, command, target, reason and short expiry; changed inputs invalidate it.
- Replay of one interaction produces one backend mutation/audit record. Same key with different input is rejected.
- Timeout after commit can be resolved through an idempotency status read; the bot never invents success or resubmits with a new key.
- Non-admin, non-owner, stale-role, missing-support-decision and audit-unavailable paths fail closed and produce no mutation.
- Denied/failed requests return sanitized messages and include correlation ID only.

## Stage 4 — Owner-only release workflow integration

**Tasks**

- Add read-only verified release status first.
- Add promotion request and, only if approved, owner-only approval record bound to exact candidate, artifact, evidence, channel, ordinal and expiry.
- Keep approval record in the reviewed Go/release workflow. Bot does not sign, edit TUF metadata, access keys, activate inventory, publish channel assignment or authorize distribution.
- Preserve explicit owner approvals for Beta/Stable and existing S14 requirements.

**Acceptance criteria**

- Non-owner and stale-owner requests are denied by Go even if bot command checks are bypassed.
- Owner confirmation binds exact digests; altered artifact/evidence/channel/ordinal, expired request and replay are rejected.
- Release service independently verifies eligibility and records its audit chain; no key or signer credential is readable by bot or bot CI.
- End-to-end tests use fake release candidates and synthetic audit entries only. Production distribution remains gated.

## Stage 5 — CI, operational qualification and deployment proposal

**Tasks**

- Add pinned Python CI for locked install, formatting/lint, static typing, unit/contract/integration tests, dependency/license/SBOM checks, secret scan and dependency vulnerability review.
- Add bot health/readiness, bounded metrics, redacted structured logs, tracing with backend request IDs, bounded shutdown, rate-limit and Discord reconnect behavior.
- Draft separate CT600 development and production VPS deployment plans; do not deploy until the relevant owner approvals, threat review and rollback/recovery evidence exist.
- Qualify secret manager integration, workload identity, least Discord permissions, TLS, egress policy, service account, resource limits, backup/restore and alerting.

**Acceptance criteria**

- Required CI checks run without Discord/backend/deployment credentials; secret and fixture scans fail on deliberate test-only probes.
- Fault tests cover Discord 429, backend 429/503, TLS mismatch, timeout, malformed/oversize response, process termination and recovery without unbounded retry or message leakage.
- Synthetic soak/load verifies concurrency caps, command queues, latency envelope, graceful shutdown, and no audit loss/idempotency duplication.
- Deployment package has independent environment configs, signed provenance/SBOM and documented rollback, but no service is deployed by this assignment.
- Separate approval exists for CT600 development and for the selected production VPS; absent approval is a BLOCKED gate, not a test failure.

## Task order and dependencies

| Order | Work package | Depends on | Exit |
| --- | --- | --- | --- |
| 0 | API/security contract | Owner scope; contract steward; Go and bot review | Approved immutable contract and golden fixtures |
| 1 | Python foundation | Stage 0 | Locked package, fakeable adapters, bounded runtime |
| 2 | Read-only UX | Stage 0–1 plus read APIs | Mocked read-only commands pass |
| 3 | Account/support mutations | Stage 0–2 plus approved service implementation | Idempotent, audited actions pass |
| 4 | Release workflow | Owner/release decisions; separate release API | Exact-digest owner approval records pass; no bot signing |
| 5 | CI and deployment qualification | Stages 1–4 | Named required checks and environment approval evidence |

## Session closeout requirements

For each implementation stage record the exact starting and ending SHA, files changed, contract version, dependency lock/toolchain identity, test commands, PASS/FAIL/BLOCKED/NOT_RUN by test scope, synthetic fixtures used, audit/idempotency evidence, secret scan and full outgoing-range review, rollback, design decisions and next stage. Do not mark later stages complete automatically. Do not authorize merging or production deployment from this backlog alone.
