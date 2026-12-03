# Motchi

Native Minecraft client. See [PLAN.md](PLAN.md) and [agent instructions](AGENTS.md) for the development roadmap and engineering boundaries.

> [!WARNING]
> **OWNER DECISION — UNRESOLVED STAGE 0 SECURITY RISK (2026-12-02)**
>
> The one-JVM-argument, installation-free startup remains a non-negotiable product requirement. The owner has decided not to stop product development solely because the first-execution trust problem remains unresolved, and intends to defer its resolution until before public/Stable release. The requested scope of this temporary risk acceptance is a strictly closed Beta with individually selected testers, not general distribution.
>
> **Known risk:** stock JDWP does not authenticate the remote debugger or establish a trusted first execution of the Motchi loader. If the startup connection or initial delivery path is compromised or substituted, unauthorized code could execute with the user's privileges before Motchi's own signature verification or authentication becomes active. Subsequent HTTPS, TUF and runtime signature checks cannot retroactively protect that first execution.
>
> The owner considers the likelihood low for the intended closed Beta; this is a subjective assessment, not an independently validated likelihood estimate. Restricted tester access does not eliminate the vulnerability, and potential impact remains severe. Testers must receive explicit disclosure of the risk before participation; isolated, disposable test environments are recommended. This documentation records the owner's intent, not a finding of security or technical feasibility, nor an independent distribution approval.
>
> **PUBLIC / STABLE RELEASE: BLOCKED until the initial trust gap is resolved and independently verified.** Revisit this decision before wider distribution. All other security requirements remain unchanged. The technical Stage 0 feasibility gate and existing test evidence classifications remain unchanged; no implementation, test PASS, or release approval is implied by this README.

## Project documentation

- [Development plan](PLAN.md)
- [Owner decisions](docs/OWNER_DECISIONS.md)
- [Startup architecture decision](docs/architecture/decisions/ADR-007-startup.md)
