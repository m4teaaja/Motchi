# Startup / Service contract proposal and decision record

**Disposition** · ACCEPT WITH EDITS, 2026-11-30, for owned standalone QA. The independent Sol review is the decision source. Exact-image launch, authenticated pairing, live Discord/PostgreSQL composition and canonical distribution remain gated. Existing Startup/Pipe V1, HTTP V1 and Runtime V1 bytes and corpora are frozen. Runtime ABI 1.0 continues with its errata. [ADR-004](../../architecture/decisions/ADR-004-loader.md) · [ADR-006](../../architecture/decisions/ADR-006-backend.md) · [ADR-007](../../architecture/decisions/ADR-007-startup.md)

| Topic | Status | Disposition |
| --- | --- | --- |
| Major and authentication | DECIDED | Use Startup/Pipe V2, S07's four-byte DEVICE_AUTH and S08's typed result. Reject mixed majors before payload and surface 102. Use 602 for service unavailability. Provider owns proofs, credentials and browser flow. |
| Verified handoff | DECIDED | Pending ARTIFACT_READY, atomic nonce spend and explicit consume acknowledgement with continuous lease and staging custody. No launch without ACK. Enforce earliest signed expiry, monotonic TTL and host deadline at equality. Started follows correlated Runtime V1 readiness. |
| Cancellation and recovery | DECIDED | Fence launch and Ready, acknowledge once after cleanup, ignore old/duplicate ACKs and fault future ones. 2 s cleanup, 120 s host deadline. Cleanup error 803. On protected 302, clear session/grants and require user Retry after cleanup. Preserve Continue without Motchi and Exit. |
| HTTP authentication and session | DECIDED | Challenge, Discord PKCE S256, refresh, Me and current-session revoke in V2. Keep exact V1 release routes. V2 Me uses a canonical Discord ID, while V1 account has alias semantics independently of regex acceptance. An additional selected-channel probe is unnecessary. |
| HTTP mapping and admission | DECIDED | Exchange 401 → 301; protected Bearer 401 → 302; valid bearer lacking grant 403 → 401; 429/503 → 601/602 with Retry-After. Reserve 32/32/96/512 account/device/source/shared units per 60 s atomically. Normal cold startup uses six protected requests. Root rotation adds versioned root GETs. Refund unstarted work once. |
| Audit and inventory | DECIDED | Durable audit includes privileged allow/deny, lifecycle, significant proof/replay and release/promotions. Atomic mutation and audit, preserve required denials during outage, 90-day minimum and verified checkpoint/restore. Keep spooling until independently qualified signed inventory, pinned immutable custody and last grant/snapshot validation. Deny with zero artifact bytes and abort failures after headers. |

## Steward choices

All rows are **DECIDED** for this QA contract version.

| Choice | Rationale |
| --- | --- |
| Keep the V1 offer prefix, append signed UTC expiry, converted deadline and publication tick to make 96 bytes. Echo the 16-byte nonce in consume and ACK. Use conservative whole milliseconds on a qualified shared monotonic clock. | Preserve descriptor fields while preventing transport delay or wall-clock changes from extending validity. The connection and generation identify the stored descriptor. |
| Overlap helper and host guards until outcome or fenced teardown. Retain a 60 s maximum offer TTL and one absolute host deadline across Retry. | Move custody without a release/reopen gap and keep startup bounded. |
| Require operation/key and Discord S256 commitment on challenge creation. Use domain-separated, length-prefixed Ed25519 transcript with state and operation context. | A nonce-only signature fails to establish operation, issuer, audience, expiry and credential binding. Bind refresh proof to the exact predecessor. |
| Use S07 baselines of 120 s challenges, 300 s access, three access sessions and 30-day Remember Me. Keep one refresh predecessor, retain original family expiry and revoke predecessor-linked access on rotation. Off retires the old family. Current DELETE revokes only the presented access session. | Bound replay and retention, honor opt-out, and distinguish access retirement from device-wide revocation. |
| Use S07's restricted admin route shapes and canonical u64 Discord IDs, strict canonical encodings and bounded V1-derived ingress. | Keep management private and auditable and remove identity and parser ambiguity. |
| Align quota windows and refund only in the original window. Set auth ingress to 12/120 and bearer-miss ingress to 96/512 source/shared per minute. Use S07's 8/16/8 concurrency and 15 s ceiling. | Isolate different work, avoid rollover refunds that mint credits and preserve a bounded QA envelope. |
| Journal denials durably on primary outage, close affected admission on journal exhaustion, and verify checkpoints independently before reopening after restore. | Preserve mandatory security evidence while allowing bounded failure. |

## Provider and consumer handoff

- S06 wires helper-owned auth, Startup/Pipe V2 transfer, pairing and exact-image proof. The draft closes staged work on CANCEL without acknowledgement and rejects started. V2 requires cleanup ACK and accepts a correlated started outcome.
- S07 wires guarded HTTP V2, replaces the nonce-only proof, reserves all four buckets atomically, and qualifies durable audit and signed inventory. Treat root rotation as a separate traversal case.
- S08 adopts the four-byte request and typed result, awaits consume off the UI thread, correlates instance readiness and preserves the explicit recovery actions. The frozen V1 post-CANCEL rule remains confined to V1.
- S09 independently validates the composed owned fixture before acceptance. Exact image and paired-process clock/lease evidence, browser redirect and OAuth composition, PostgreSQL recovery, and trusted ingress/scale-out remain open technical gates.

[Startup V2 and Pipe binding](../../../contracts/startup/STARTUP_V2.md) · [HTTP V2 and goldens](../../../contracts/http/HTTP_V2.md)
