# Startup / Service contract proposal and decision record

**Disposition** · Fifth-pass REWORK corrections in the owned standalone QA contract draft, 2026-11-30. The independent review must be renewed on this revision before integration. Exact-image launch, authenticated pairing, live Discord/PostgreSQL composition and canonical distribution remain gated. Existing Startup/Pipe V1, HTTP V1 and Runtime V1 bytes and corpora are frozen. Runtime ABI 1.0 continues with its errata. [ADR-004](../../architecture/decisions/ADR-004-loader.md) · [ADR-006](../../architecture/decisions/ADR-006-backend.md) · [ADR-007](../../architecture/decisions/ADR-007-startup.md)

| Topic | Status | Disposition |
| --- | --- | --- |
| Major and authentication | DECIDED | Use Startup/Pipe V2, S07's four-byte DEVICE_AUTH and S08's typed result. Reject mixed majors before payload and surface 102. Use 602 for service unavailability. Provider owns proofs, credentials and browser flow. |
| Verified handoff | DECIDED | Pending ARTIFACT_READY, atomic nonce spend and explicit consume acknowledgement with continuous lease and staging custody. No launch without ACK. Enforce earliest signed expiry, monotonic TTL and host deadline at equality. Started follows correlated Runtime V1 readiness. |
| Cancellation and recovery | DECIDED | Fence launch and Ready, acknowledge once after cleanup, ignore old/duplicate ACKs and fault future ones. 2 s cleanup, 120 s host deadline. Cleanup error 803. On protected 302, clear session/grants and require user Retry after cleanup. Preserve Continue without Motchi and Exit. |
| HTTP authentication and session | DECIDED | Challenge, Discord PKCE S256, refresh, Me and current-session revoke in V2. Keep exact V1 release routes. V2 Me uses a canonical Discord ID, while V1 account has alias semantics independently of regex acceptance. An additional selected-channel probe is unnecessary. |
| HTTP mapping and admission | DECIDED | Exchange 401 → 301; protected Bearer 401 → 302; valid bearer lacking grant 403 → 401; 429/503 → 601/602 with Retry-After. Reserve 32/32/96/512 account/device/source/shared units per 60 s atomically. Normal cold startup uses six protected requests. Charge every attempted root GET including the terminal 404 probe. Refund unstarted work once. |
| Audit and inventory | DECIDED | Durable audit includes privileged allow/deny, lifecycle, significant proof/replay and release/promotions. Atomic mutation and audit, preserve required denials during outage, 90-day minimum and verified checkpoint/restore. Keep spooling until independently qualified signed inventory and pinned immutable custody. Always perform the final grant/snapshot checks. Deny with zero artifact bytes and abort failures after headers. |

## Steward choices

All rows are **DECIDED** for this QA contract version.

| Choice | Rationale |
| --- | --- |
| Keep the V1 offer prefix, append signed UTC expiry, converted deadline and publication tick to make 96 bytes. Echo the 16-byte nonce in consume and ACK. Use conservative whole milliseconds on a qualified shared monotonic clock. | Preserve descriptor fields while preventing transport delay or wall-clock changes from extending validity. The connection and generation identify the stored descriptor. |
| Overlap helper and host guards until outcome or fenced teardown. Retain a 60 s maximum offer TTL and one absolute host deadline across Retry. | Move custody without a release/reopen gap and keep startup bounded. |
| Require operation/key and Discord S256 commitment on challenge creation. Use domain-separated, length-prefixed Ed25519 transcript with state and operation context. | A nonce-only signature fails to establish operation, issuer, audience, expiry and credential binding. Bind refresh proof to the exact predecessor. |
| Use S07 baselines of 120 s challenges, 300 s access, three access sessions and 30-day Remember Me. Keep one refresh predecessor, retain original family expiry and revoke predecessor-linked access on rotation. Off retires the old family. Current DELETE revokes only the presented access session. | Bound replay and retention, honor opt-out, and distinguish access retirement from device-wide revocation. |
| Use S07's restricted admin route shapes and canonical u64 Discord IDs, strict canonical encodings and bounded V1-derived ingress. | Keep management private and auditable and remove identity and parser ambiguity. |
| Align quota windows and refund only in the original window. Set auth ingress to 12/120 and bearer-miss ingress to 96/512 source/shared per minute. Retain S07's auth/protected/delivery shared concurrency and 15 s ceiling. | Isolate different work, avoid rollover refunds that mint credits and preserve a bounded QA envelope. |
| Journal denials durably on primary outage, close affected admission on journal exhaustion, and verify checkpoints independently before reopening after restore. | Preserve mandatory security evidence while allowing bounded failure. |

## Rework decisions

| Choice | Status | Rationale |
| --- | --- | --- |
| Use the configurable canonical HTTPS origin in `MOTCHI_PUBLIC_URL` and exact Discord callback with `identify`, confidential server exchange, and a REST-only bot. Require strict once-decoded code or denial, state and exact issuer. | DECIDED | Match the enrolled redirect and keep provider secrets and codes within their designated boundaries. The callback uses the same 303 for all processed well-formed query outcomes. That avoids disclosing live state and clears the query before rendering static completion HTML. The query-free 200 serves a read-only confirmation form. |
| Apply 8,192-byte callback line and 2,048 decoded code byte caps, common 16,384-byte aggregate and 64-field bounds, and complete query suppression at every logging layer. | DECIDED | One fully percent-encoded valid code fits alongside the correlation fields. Only the exact callback GET is eligible for the larger line. |
| Return empty pending 202 with Retry-After 10, with serial polls until either original transaction cutoff or the host deadline. Spend the challenge only when claiming the confirmed code. Invalidate challenges on clock-epoch change and require fresh authentication after an ambiguous or lost success. | DECIDED | Bound load and replay and ensure no late issuance. The helper anchors its local monotonic cap at challenge request dispatch to avoid extending server expiry. Pending polls cannot consume the operation or race into duplicate exchange. |
| Limit root traversal to 26 attempted GETs per startup, including the terminal 404, with 32 total account/device units per window and six baseline requests. | DECIDED | Leave room for the cold path within one window and cap traversal even across window boundaries. Reject if a traversal cannot finish under both limits. |
| Auth/browser/lookup/protected/delivery shared caps 8/4/8/16/8, per-source 2/1/2/2/2 and resolved-account 1/1/none/2/2. Cap one active auth exchange or poll per challenge. Separate browser quota at 12/source and 120/shared per minute across start, callback and confirm. | DECIDED | Prevent one source/account from consuming a lane. Keep callback and lookup responsive while auth or delivery is busy. Separate callback quota lets a browser complete authorization without sharing the helper poll budget. |
| Round-robin by eligible source, then by resolved account behind shared NAT. A source cursor selects the next eligible source before account preference. Each lane queues at most its active cap, with one waiter per unresolved source or resolved account and two total per source. | DECIDED | Bound one caller's footprint and skip blocked identities without head-of-line blocking. Prior to resolution trusted source is the available identity. |
| Isolate V1 fixture listener, credentials and digests. Use frozen V1 errors/headers on retained release paths with V2-only authorization. | DECIDED | Preserve older wire consumers and keep fixture credentials out of V2 and delivery. |
| Protected 302 enters Cancelling before work can proceed, invalidates grants/access, and keeps CANCEL admission open. Latch the first cancellation deadline before sending. Timely cleanup preserves 302. Timeout or failure yields 803 and quarantines unretired resources. Require both owners retired and an authenticated pair before Retry. | DECIDED | Prevent late progress or a second cancel from extending teardown, and keep Retry safe after timeout or lost transport. Continue and Exit remain bounded by the independent host. |
| An audited definitive entitlement denial with a valid refresh predecessor retires that family and its linked access. A proven pre-commit outage leaves it unchanged and consumes a challenge only if already spent. Reset permits authorized interactive rebind by the same key, with revoke and disable terminal in this contract. | DECIDED | Preserve current authorization under race and outage, and keep HWID reset from turning into key recovery. Definitive refresh denial maps to non-retryable Startup 401, so the next permitted startup requires interactive authentication. Empty grants remain available for eligible members with no channel role. |
| Invalidate access across clock epochs. Use immutable UTC refresh expiry and a durable accepted-time floor with qualified conservative UTC on restart. Block unreconciled restore. | DECIDED | Avoid resurrecting expired or revoked tokens while supporting Remember Me through qualified restarts. |
| Audit recognized proof failures/replays, callback denial, provider denial, lifecycle and privileged decisions, entitlement changes, and release outcomes. Join assignment/evidence/descriptor/profile exactly under the signed snapshot. Keep final grant and snapshot checks with or without qualified spooling. | DECIDED | Preserve independently verifiable authorization and provenance at response start. The signed assignment authenticates the exact evidence bytes by hash. |

## Third-pass decisions

| Choice | Status | Rationale |
| --- | --- | --- |
| Bind the browser before redirect using a local start code and an origin cookie. Require the separate helper-displayed confirmation code on the completion page. Qualify Discord-side S256 enforcement and downgrade rejection. | DECIDED | A forwarded authorization link supplies neither the bound browser cookie nor proof of local consent. Independent codes keep the start capability separate from confirmation. The enrolled provider must enforce the verifier even for a confidential client. |
| Use origin 503 `refresh_not_committed` only with proof of no commit. Use 500 `refresh_outcome_unknown` for uncertain commit. Treat gateway failures and indeterminate responses as ambiguous and re-authenticate interactively. | DECIDED | Preserve a usable predecessor only with an authoritative outcome. A helper that may have lost the successor must not retry the predecessor. |
| Reject a stale admission reservation at dispatch before work starts with 503 and Retry-After. Apply a bounded source cursor before per-source account preference. | DECIDED | A stale reservation cannot fund new-window work. Rejection keeps debits atomic. A sustained source cannot be bypassed because another source has newer accounts. |
| Match the nullable V1 assignment tag name to the evidence tag name. Verify the exact evidence digest held by the signed role to authenticate the tag object. | DECIDED | V1 assigns a name, and the authenticated evidence supplies the immutable object without a lookup through a mutable ref. |

## Fourth-pass decisions

| Choice | Status | Rationale |
| --- | --- | --- |
| Serve both query-free forms with `same-origin` and require the exact Motchi Origin on both POSTs. Keep `no-referrer` on both redirects. Permit the enrolled Discord origin in the start page CSP and keep completion `form-action` same-origin. | DECIDED | The browser sends the required Origin on form submission and can follow the start redirect without forwarding a referrer. |
| Pin Discord calls to the exact enrolled HTTPS endpoints. Refuse server-side redirects, use form-encoded token redemption and suppress credential-bearing diagnostics on success and failure. | DECIDED | Credentials stay within the enrolled exchange and diagnostics retain only bounded outcome data. |
| Model callback `code` and `error` as distinct alternatives. Stage and claim `code=access_denied` as opaque input. | DECIDED | Only the provider's `error=access_denied` alternative represents denial. |

## Fifth-pass decisions

| Choice | Status | Rationale |
| --- | --- | --- |
| Require separate approval of the provider-verified Discord username and ID from the bound browser before device binding or session issuance. Preserve independent local-code confirmation before OAuth redemption. | DECIDED | A callback carrying the disclosed OAuth state and S256 commitment can reach the original browser. Showing the verified account gives the user a chance to reject it. |
| Map live provider timeout, 429 and 5xx to 503 with Retry-After 10. Map refused 3xx and malformed responses to generic 401 without a retry hint. Terminate and clear the claim in every case. | DECIDED | Temporary provider outages can advise a fresh explicit attempt. Provider failures cannot replay the spent claim or create a device or session. |

## Final P2 review decisions

| Choice | Status | Rationale |
| --- | --- | --- |
| Bind both approval and rejection forms to the live claim with a hidden, one-use token. Check it against the cookie-selected claim before evaluating the decision or account ID. | DECIDED | If another same-account sign-in replaces the cookie, the old form receives generic 401 and leaves the current claim and cookie intact. |
| Map live non-timeout DNS, TLS, connection reset and transport-truncated body failures to 503 / Startup 602 with Retry-After 10. Expiry and received 429, 5xx or 3xx status take precedence as specified in HTTP V2. | DECIDED | Transport failure terminates the spent claim. The fixed hint applies only to a fresh explicit attempt with TLS verification enforced. |

## Provider and consumer handoff

- S06 wires helper-owned auth, Startup/Pipe V2 transfer, pairing and exact-image proof. The draft closes staged work on CANCEL without acknowledgement and rejects started. V2 requires cleanup ACK and accepts a correlated started outcome.
- S07 wires guarded HTTP V2, replaces the nonce-only proof, reserves all four buckets atomically, and qualifies durable audit and signed inventory. Count every root attempt against delivery admission, including the terminal probe.
- S08 adopts the four-byte request and typed result, awaits consume off the UI thread, correlates instance readiness and preserves the explicit recovery actions. The frozen V1 post-CANCEL rule remains confined to V1.
- Each S06, S07 and S08 alignment pass records its reviewer, verdict, evidence and the same full corrected contract commit SHA in its alignment handoff, then links that record in its checklist item. Repeat exact-SHA sign-off for any change to the contract candidate. Prior feedback and passing goldens do not satisfy these gates.
  - [ ] **S06 helper/provider · BLOCKED.** Review local code display and cleanup, proof-bound polling through account approval, provider retry hints for fresh attempts, authoritative refresh results versus lost/gateway responses, interactive recovery and custody.
  - [ ] **S07 service/provider · BLOCKED.** Review bound browser, forwarded-link rejection and wrong-account refusal, enrolled provider failure mapping and terminal cleanup, diagnostic suppression, provider-side S256 downgrade tests, commit/rollback and gateway behavior, dispatch rollover and sustained source fairness, durable audit and tagged inventory joins.
  - [ ] **S08 Startup consumer · BLOCKED.** Review off-thread browser confirmation and account decision, refresh 301/602 recovery with explicit Retry, protected-302 cleanup, first CANCEL deadline and Retry quarantine.
  - [ ] **Independent review · BLOCKED.** Verify the corrected SHA, new goldens, V1 byte identity and evidence for the owned standalone QA scope.
- S09 independently validates the composed owned fixture before acceptance. Exact image and paired-process clock/lease evidence, browser redirect and OAuth composition, PostgreSQL recovery, and trusted ingress/scale-out remain open technical gates.
- **Live S07 real-browser gate · NOT_RUN.** Submit the start, local-code and account decision forms in a real browser, including Chromium. Verify the exact Origin on each POST, the Discord navigation under the start CSP without a Referer, query and referrer suppression on the callback 303, and the decision 204 with cookie clearance. Verify the disclosed-link wrong-account case and that rejection prevents device binding and issuance. Verify that an old decision form fails after a newer same-account tab replaces the cookie and that the newer decision still succeeds. Record redacted evidence on the composed S07 revision.

[Startup V2 and Pipe binding](../../../contracts/startup/STARTUP_V2.md) · [HTTP V2 and goldens](../../../contracts/http/HTTP_V2.md)
