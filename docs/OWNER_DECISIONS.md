# Owner decisions (final, 2026-11-29)

Binding for the current campaign. They supersede conflicting earlier wording in PLAN, ADRs, session prompts and requirements. Reconciliation of those documents is tracked in [the orchestrator handoff](development/ORCHESTRATOR_HANDOFF.md) (LD-12). Where an owner decision names a technical gate that is not yet demonstrated, the item stays open until evidence exists; nothing is silently weakened. The [open-decision register](OPEN_DECISIONS.md) points here.

## OD-01 · Bootstrap and game integration

The requirement is **no permanent installation and no additional end-user setup**, not a ban on temporary files or processes.

Intended flow:

1. The user configures one JVM argument.
2. The user starts Minecraft normally through any launcher.
3. Minecraft startup is temporarily suspended.
4. A temporary loader is downloaded and started through a secure, supported bootstrap mechanism.
5. The loader handles authentication, build selection, runtime provisioning, verification and initialization.
6. After successful initialization Minecraft continues its normal startup.
7. The temporary loader terminates and its temporary files are cleaned up.
8. Motchi stays operational for the whole Minecraft session.

Permitted: temporary executables, temporary loader processes, temporary runtime files, remote backend infrastructure, automatic cleanup of temporary application files.

Still prohibited: permanent loader installation, custom Minecraft launchers, separate installers, manual DLL/JAR placement, end-user setup beyond the single JVM argument, permanently running background services.

The single JVM argument remains a core product requirement. Review the existing proofs of concept before duplicating research or reopening settled decisions. The secure, supported bootstrap mechanism still needs technical validation and independent review; this clarification is **not** approval of an insecure remote-debugging or code-execution mechanism. **OD-01 is not technically resolved until the complete supported startup flow has been demonstrated.**

## OD-02 · Infrastructure

Use CT 600 for the entire current development and test campaign: backend and required development services on CT 600, maintainable and portable configuration, secrets outside the repository, no unnecessary extra infrastructure. Production hosting, a dedicated VPS, a public domain, website and forum are out of scope. CT 600 is **not** approved for public production distribution.

## OD-03 · Identity, authentication and device management

Discord is the identity and entitlement provider. No independent username/password registration.

- Discord account authentication, server membership verification, server-side Discord role verification.
- One registered device per account; HWID-based device binding to discourage account sharing; server-side registration and management; revocable device authorization.
- HWID alone is never a sufficient credential: use a secure device-bound authentication mechanism.
- HWID resets are exclusively managed by authorized administrators (Discord support ticket, restricted admin command to inspect account/device, legitimacy decision, authorized reset command). No automatic or user-controlled reset. Admin commands enforce permissions server-side; sensitive information is never public. Resets and relevant security events go to an audit log.

## OD-04 · Channel authorization

Hierarchical Discord role-based access control:

| Discord role | Stable | Beta | Dev |
| --- | --- | --- | --- |
| Customer | Yes | No | No |
| Beta Tester | Yes | Yes | No |
| Developer | Yes | Yes | Yes |
| Admin | Yes | Yes | Yes |

Enforced by the backend, not by hiding UI options. Verify current entitlements on every startup and when serving protected binaries. Revoked roles, permissions or device authorizations prevent later unauthorized access. Short-lived sessions and secure token handling; agents choose technical defaults for token lifetimes, quotas, rate limits and revocation behavior.

## OD-05 · Automatic login and error handling

Server-managed Remember Me tied to the registered device. First start: Discord authentication, membership and role check, device registration, build selection. Later starts: secure device authentication, current server-side permission check, no interactive Discord login while authorization remains valid, straight to build selection. This never bypasses current entitlement verification.

Recoverable startup failures (authentication, provisioning, connectivity and similar) show a clear message with **exactly three actions**: **Retry**, **Continue without Motchi** (normal Minecraft startup without Motchi), **Exit** (abort Minecraft startup). Failure paths never leave the JVM suspended indefinitely. Agents own the UI design review, accessibility review and error-path tests.

## OD-06 · Reference project ownership

Both reference projects belong to the owner. Reuse, adaptation, improvement and integration of relevant first-party code from either project is explicitly authorized (architecture, native runtime, rendering, GUI components, utilities, implementations, research). Do not rewrite working components solely because they come from reference B. Respect third-party licenses and attribution. Reuse stays inside the campaign scope and quality bar.

## OD-07 · Supported platforms

| Component | Target |
| --- | --- |
| Operating system | Windows 10 and Windows 11, x64 |
| Minecraft | 26.3 |
| Java | Java 25 |
| Launchers | Common Minecraft launchers |
| GPU vendors | NVIDIA, AMD, Intel |
| Windowed mode | Supported |
| Borderless fullscreen | Supported |
| Exclusive fullscreen | Optional, if reliably achievable |
| Multiple monitors | Supported |
| DPI scaling | Supported |
| Linux, macOS | Out of scope |

Avoid unnecessary dependence on a launcher, GPU vendor, resolution, monitor arrangement or DPI setting. Agents define the exact compatibility matrix and performance budgets and validate every claim with evidence; no support is claimed for untested configurations.

## OD-08 · Release trust and channel management

Three channels. **Dev**: coding agents may publish automatically after the required automated checks. **Beta**: completed, tested dev builds may be proposed; only the owner decides promotion; agents never promote automatically. **Stable**: considered after sufficient Beta testing, positive feedback and resolved bugs; only the owner decides; agents never promote automatically.

Release security: sign all distributed builds, maintain signed release metadata, verify artifacts before loading, separate development and production trust environments, never reuse research keys for production, protect root signing material separately from routine build infrastructure, prevent unauthorized publication and promotion, keep release and promotion audit logs. Agents document and propose key custody, quorum, rotation, expiration, recovery, freshness and revocation policy; unresolved production key-management decisions stay explicitly documented.

## OD-09 · Current development scope

Only the Motchi foundation: bootstrap and temporary loader, backend, Discord authentication, device authorization and HWID management, build selection, signed runtime provisioning, native runtime, rendering, ClickGUI, extensible module infrastructure, security, stability, performance, automated tests, documentation. No concrete gameplay modules, additional platforms or unrelated features.

**Critical overlay requirement.** The overlay stays operational for the whole Minecraft session independently of the ClickGUI. Opening or closing the ClickGUI never starts, stops, suspends or destroys the rendering infrastructure; the ClickGUI is a configuration interface, not the owner of the rendering lifecycle; the architecture supports future render modules while the ClickGUI is closed. Validate: rendering with ClickGUI open and closed, repeated open/close, Minecraft screen transitions, resizing, fullscreen transitions, minimize/restore, resource cleanup at Minecraft shutdown, low render and idle overhead. Use dummy or diagnostic render components to validate the infrastructure.

## OD-10 · Engineering defaults

Approved: C++20, D3D12, DirectComposition, Go backend, TUF-based release trust, a unified C ABI contract. No unnecessary rewrites or migrations; improve on measurable evidence.

## OD-11 · Release approval

The owner alone approves Beta and Stable publication. Agents do testing, independent review, security review, real-game validation, operational validation, artifact verification, documentation, blocker resolution and release recommendations, but never approve or publish Beta or Stable. Promotion authority does not waive security or acceptance gates; distribution readiness needs evidence, not just passing unit tests.

## OD-12 · Runtime persistence

Motchi is freshly downloaded on every authorized Minecraft startup. No persistent runtime cache. Every startup: establish valid authorization, verify current channel entitlements, present the authorized build selection, download the selected runtime, verify signatures and integrity, initialize the verified runtime. Temporary files are fine and are cleaned up when no longer needed (subject to OS constraints). Remember Me and device authorization are independent of runtime persistence.

## A · Git integration and final merge

Work continues on `integration/autonomous-dev`. When `PLAN.md` is fully completed and all applicable acceptance criteria have passed: final integration review, full relevant test suite, complete documentation and evidence, **merge into `main` without further owner approval**, verify that `main` is healthy. Merging to `main` does not authorize Beta or Stable publication. No premature merge of incomplete work.

## B · Pixel tests and capture profile

The agents fully own the S01 pixel tests and the capture profile: configuration, rendering validation, independent review, corrections and final technical acceptance. No personal visual approval is needed.

## C · Branch cleanup

After the successful final merge and verification of `main`, clean up all remaining project development and test branches, including `fix/S00-ci-gate-negative-probe`. First preserve relevant research, results and evidence in repository documentation and verify that no necessary unmerged work is lost; delete obsolete local and remote project branches. At the end of the campaign `main` is the only project branch.

## Execution rules

Treat these decisions as binding, reconcile conflicting documents, continue every session that is not blocked, reuse verified research and implementations, keep independent review and evidence-based acceptance, never silently weaken a requirement, do not expand scope, do not mark unresolved technical issues complete, and escalate only genuinely new decisions.

## 2026-12-05 · Blocker and defect resolution campaign

Priorities, rules and the live list of the ten problems: [blocker campaign](BLOCKER_CAMPAIGN.md). OD-01 stays deferred as recorded in the README; distribution gates are unchanged.

## 2026-12-05 · Minecraft host model and MOT-004

- **D1:** H2 (in-process adapter) is the preferred target architecture, for further specification and independent review. H1 does not meet Motchi's long-term product requirements. H3 stays unwanted because of the additional mod installation.
- **D2:** No Motchi process may intentionally keep running after Minecraft has ended.
- **D3:** The H1 limitations are acceptable for synthetic tests only, not for the final product.
- **D4:** No. Faulty input forwarding is not accepted as final product behaviour.
- Choosing H2 is not a blanket approval of unreviewed game hooks or unsafe bootstrap mechanisms. Concrete interfaces are specified separately and independently reviewed.
- **MOT-004:** the [proposed values](development/proposals/MOT-004_BUDGET_PROPOSAL.md) are approved as a provisional qualification target. The contract steward reviews them. CPU time, repeatability, boundary cases and sufficient reserve still have to be proven.
- OD-01 and the documented README risk decision are unchanged.

## 2026-12-05 · Symbol files (BLD-01)

- PDB files are excluded from the distribution package and from the mandatory byte-for-byte reproducibility comparison.
- PDB files are archived separately and access-protected, uniquely bound to build, commit and the matching EXE or DLL.
- The exception is recorded in [ADR-005](architecture/decisions/ADR-005-release.md). EXE, DLL and other shipped files keep the existing reproducibility requirements.
- The observed 73-byte executable difference is investigated separately. No further work on PDB byte identity is needed.
