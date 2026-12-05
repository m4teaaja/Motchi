# MOT-004 · native verifier work budget proposal

**Date** · 2026-12-05. **Status** · Approved by the owner on 2026-12-05 as a **provisional qualification target** only; contract steward review pending. CPU time, repeatability, boundary cases and reserve are still unproven. No cap is enforced or changed by this document. MOT-004 stays **BLOCKED** until boundary measurements and independent review exist.

Source of measured values: [aggregate work run](../../quality/runs/standalone/native-tuf-aggregate-work.md) (Windows x64, synthetic graph, one run each; CPU model and OS build not recorded).

| Limit per verification attempt | Enforced today | Measured | Proposed qualification target |
| --- | --- | --- | --- |
| Authorized keys per role | no numeric cap | 32 per role exercised | 32 |
| Detached signature checks, failed ones included | no cap | 352 accepted, 351 rejected | 352 |
| Canonical bytes produced | 32 MiB per output in the native test; no total cap | 402,969 B | 1 MiB total |
| Consecutive root rotations | no cap | 2 | 2 |
| Bytes passed to signature checks | no cap | 8,473,376 B | 16 MiB |
| Wall time, local metadata verification | no cap | 182.9 and 183.2 ms, single runs | 1,000 ms |
| CPU time | no cap | **not measured** | 750 ms |

Arithmetic: 352 = (2 rotations × 3 root checks + 5 final role checks) × 32 keys. The key, check and rotation targets leave **no margin** above the exercised shape. The time targets are not worst-case measurements; 1,000 ms is chosen against the proposed 4 s p95 download-and-verify budget in [performance budgets](../../quality/PERFORMANCE_BUDGETS.md).

**Not measured:** CPU time, worst-case wall time, peak memory, the Go verifier's work counts, a representative real signed inventory, the minimum supported host.

**Decision (answered yes, see status):** approve the table as the **qualification target** and let the contract steward review the limits before any enforcement? Yes or no. A yes changes no schema. Enforcing key, rotation or work limits as rejection rules later changes acceptance policy and needs the steward's approval.

**After approval:** measure the exact candidate on the declared minimum Windows host, repeated at the limit and just over it, with late success, both rotation threshold failures and the noncanonical-key rejection; confirm over-limit rejection happens before target fetch, state change and activation; check that a representative signed inventory fits; then independent review.

## Contract steward review · 2026-12-05

Independent read-only review in the steward role: **accept as qualification target**; **do not enforce**. Validly signed repositories that the incumbent Go verifier accepts can exceed every work limit:

- More than 2 rotations: a client that was offline across three root versions needs three steps; HTTP V2 allows up to 26 root requests including the terminal probe.
- Keys and checks: Go accepts 33 eligible keys in a role (363 checks in the same shape); a third rotation at 32 keys needs 448 checks.
- Canonical bytes: the raw caps alone sum to 12,528,384 B before rotations.
- Signed work: four checks over a near-cap 5,000,000 B targets document need about 20 MB, above 16 MiB.

Enforcing any of the five work limits, or a time cut-off that changes acceptance, needs a steward contract change, an ADR-005 amendment, versioned goldens and contract tests, provider and consumer sign-off, and defined publisher preflight and offline-client recovery that keeps trust floors. Evidence required first: pinned source, artifact, toolchain and minimum host; cold and warm repeats with Go parity at limit−1, limit and limit+1, separately and combined; CPU, wall-time tail, peak memory and exact work counters; reserve on the worst supported cases; a representative signed inventory; independent review.
