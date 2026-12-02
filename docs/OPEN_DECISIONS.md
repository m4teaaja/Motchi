# Owner decision register

**Baseline · 2026-11-28. Owner decisions recorded 2026-11-29: [OWNER_DECISIONS](OWNER_DECISIONS.md) is authoritative and supersedes conflicting wording here and in older documents.** Docket changes require an owner record linked from the handoff and the relevant ADR. A decision is **DECIDED** when the owner has chosen; the technical gate named in the last column stays open until evidence exists.

| ID | State | Decision (see OWNER_DECISIONS) | Remaining technical gate |
| --- | --- | --- | --- |
| OD-01 | DECIDED, **technically unresolved** | One JVM argument; temporary loader, temporary files and processes permitted; no permanent install, custom launcher, installer, manual DLL/JAR, extra setup or permanent background service | The secure, supported bootstrap mechanism needs technical validation and independent review; not resolved until the complete supported startup flow is demonstrated. Insecure remote debugging or code execution is not approved. Blocks real-game S13 integration and acceptance. Approved owned fixtures and S05–S12 component work may continue. [S13 status and exit criteria](handoffs/S13.md) |
| OD-02 | DECIDED | CT 600 hosts backend and development services for the whole development and test campaign; secrets outside the repository; no extra infrastructure | CT 600 is not approved for public production distribution; production hosting, VPS, domain, website and forum are out of scope |
| OD-03 | DECIDED | Discord is identity and entitlement provider; no username/password system; membership and role checks server-side; one device per account; HWID binding plus a secure device-bound credential; admin-only audited HWID reset | Implementation and security review (S07, S08, S06) |
| OD-04 | DECIDED | Hierarchical Discord roles: Customer (Stable), Beta Tester (+Beta), Developer and Admin (+Dev); backend enforcement, per-startup and per-download checks, short-lived sessions | Agents choose token lifetimes, quotas, rate limits and revocation behavior; tests required |
| OD-05 | DECIDED | Server-managed Remember Me tied to the registered device, never bypassing current entitlement checks; recoverable failures show exactly Retry, Continue without Motchi, Exit; JVM never suspended indefinitely | UI design and accessibility review and error-path tests by agents |
| OD-06 | DECIDED | Both references belong to the owner; reuse, adaptation and integration authorized; respect third-party licenses | Record provenance per reused file; no needless rewrites |
| OD-07 | DECIDED | Windows 10/11 x64, Minecraft 26.3, Java 25, common launchers, NVIDIA/AMD/Intel, windowed and borderless, exclusive fullscreen optional, multi-monitor and DPI supported; Linux and macOS out of scope | Agents define the compatibility matrix and budgets; no claim without evidence |
| OD-08 | DECIDED | Dev, Beta, Stable channels; agents may publish Dev after automated checks; only the owner promotes to Beta and Stable; signed builds and metadata, separated trust environments, audit logs | Agents propose key custody, quorum, rotation, expiry, recovery, freshness and revocation; unresolved production key management stays documented |
| OD-09 | DECIDED | Scope is the foundation only; overlay stays alive for the whole session independent of the ClickGUI; no gameplay modules | Validation matrix in OWNER_DECISIONS OD-09 (S02, S04, S09, S10) |
| OD-10 | DECIDED | C++20, D3D12, DirectComposition, Go backend, TUF release trust, unified C ABI approved | none |
| OD-11 | DECIDED | Owner alone approves Beta and Stable; agents recommend and gather evidence; gates are never waived | Distribution readiness needs evidence, not unit tests alone |
| OD-12 | DECIDED | Fresh download of the runtime on every authorized startup; no persistent runtime cache; temporary files cleaned up | Provisioning and cleanup tests (S06) |
| A | DECIDED | Final merge of `integration/autonomous-dev` into `main` without further approval once PLAN is complete and all acceptance criteria pass; merging does not publish Beta or Stable | Final integration review, full suite, healthy `main` |
| B | DECIDED | Agents own S01 pixel tests and capture profile and their technical acceptance | Independent review recorded in the S01 handoff |
| C | DECIDED | After the final merge, delete all other project branches incl. `fix/S00-ci-gate-negative-probe`; `main` is the only remaining project branch | Preserve evidence in docs first; verify no unmerged work is lost |

[Security and production prerequisites](security/THREAT_MODEL.md) · [Master plan](../PLAN.md)
