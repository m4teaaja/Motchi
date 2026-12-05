# OD-01 · Trusted first entry: remaining question and alternatives

> **Superseded** by [OD01_FINAL_DECISION.md](OD01_FINAL_DECISION.md) (2026-12-05), which found its route survey too broad in three places. Kept as a record.

**Date** · 2026-12-05. **Owner direction** · OD-01 stays unchanged: no manually placed starter file, no additional installation, no own launcher. Product requirements change only with the owner's consent. **Method** · Desk check of vendor documentation on top of the proof-of-concept and S13a records. Nothing was executed, no remote load was tried, and this is not a new general feasibility study. **Status** · Research record. It approves no mechanism and changes no gate.

## Three separate questions

| Question | State | Basis |
| --- | --- | --- |
| **Technical feasibility** once trusted code runs | Two separate research results, one profile, not re-researched; product gates unchanged. (a) Reference B's staged **Java** provisioning: sign-in, entitlement, build selection, signed download, verification, in-memory load, start and exit in Minecraft 26.3. (b) The 02G run: a hash-pinned **native** DLL with an overlay, attached through research-only game hooks. Verified **native** provisioning is not demonstrated. | Reference B final audit; [source audit](SOURCE_REPOSITORY_AUDIT.md); [native game findings](NATIVE_GAME_INTEGRATION_FINDINGS.md) |
| **Initial trust**: how the first Motchi bytes get onto the machine and are authenticated before they run | **Unresolved.** The subject of this record. | Reference B ADR-001 (G2 NO-GO) and final audit; S13a on `codex/s13a-supported-host-decision` |
| **Minecraft host integration**: an approved way to receive frames, input, surface facts and shutdown | Shown by a research harness that transforms game classes. No approved interface. A separate approval that a solved bootstrap would not grant. | [Findings](NATIVE_GAME_INTEGRATION_FINDINGS.md); [S13 handoff](../handoffs/S13.md) |

## What OD-01 demands of the first step

Motchi may place nothing permanently on the machine and asks the user only for one JVM argument. So a **trusted first component that is already there** must, started through that argument:

1. fetch Motchi bytes,
2. verify those exact bytes against Motchi's release policy **before** executing them (the trust anchor may come with the argument or already be provisioned by a trusted platform),
3. execute exactly the verified bytes,
4. stay bounded and offer Retry, Continue without Motchi and Exit (OD-05).

## Supported routes checked

| Route | What the documentation says | Against OD-01 |
| --- | --- | --- |
| `-javaagent:jarpath`, `-agentpath:pathname`, `-agentlib:name` | Take a JAR path, an absolute library path or a library name ([JDK 25 `java`](https://docs.oracle.com/en/java/javase/25/docs/specs/man/java.html)). No option read fetches from a URL or checks a hash or publisher. | The file must already exist. Fails 1 and 2. |
| Class path, module path, boot class path, `@argfile`, `-D` properties | Local files or plain data. | Same. |
| Debugger option (`-agentlib:jdwp`) | Can connect out, with a plain handshake and no peer authentication; the peer gets debugger authority (reference B ADR-001). | Fails 2. Excluded: debugger exposure and arbitrary remote execution. |
| Remote management (JMX) options | Open a listener on the user's machine and need configuration to be protected. Not examined further. | Excluded category: remote management of the game JVM; does not deliver code from Motchi at start. |
| An option pointing at a network share (SMB) | Guest access is commonly disabled; the default varies by Windows edition and build ([insecure guest logons](https://learn.microsoft.com/en-us/windows-server/storage/file-server/enable-insecure-guest-logons-smb2-and-smb3)). | A public share would need credentials or weakened security. Nothing checks Motchi's release policy. Fails 2. |
| The same with Kerberos mutual authentication and UNC hardening (also Windows 10) | Needs an established trust environment such as a managed domain ([SMB interception defence](https://learn.microsoft.com/en-us/windows-server/storage/file-server/smb-interception-defense)). | Not available to end users without setup; no release verification. |
| The same over SMB over QUIC | TLS-authenticated server; the client exists on Windows 11 only ([SMB features](https://learn.microsoft.com/en-us/windows-server/storage/file-server/smb-feature-descriptions)). | Rejected: fails Windows 10 (OD-07), and dropping Windows 10 would still leave release verification, share authorization and OD-05 unsolved. |
| The same over WebDAV | The Windows WebClient service is deprecated and not started by default ([deprecated features](https://learn.microsoft.com/en-us/windows/whats-new/deprecated-features)). | Needs setup; no publisher check. |
| Windows App Control for Business (Windows 10 and 11) | Enforces native publisher and hash rules ([overview](https://learn.microsoft.com/en-us/windows/security/application-security/application-control/app-control-for-business/appcontrol-and-applocker-overview)). | A partial facility only: needs a deployed policy and only controls execution. Download, release verification and OD-05 still have no owner. |
| Launcher pre-launch or wrapper commands, environment variables | Not a JVM argument, launcher specific or extra setup. | Fails the one-argument and any-launcher requirement. |

A Java agent loaded **directly** at startup also fails step 4: if loading fails, the JVM aborts ([instrumentation specification](https://docs.oracle.com/en/java/javase/25/docs/api/java.instrument/java/lang/instrument/package-summary.html)) and nothing can offer Continue without Motchi. An already trusted component could own the deadline and the three actions; none was found. No row was tested.

## Conclusion

**No supported and trustworthy route is known that meets all of OD-01.** These are gaps in the routes checked, not a proof that none exists. A candidate qualifies if it names a documented facility, usable on stock Windows 10 and 11 with Java 25, that meets steps 1 to 4.

## Where requirements collide

| # | Requirement A | Requirement B | Gap found |
| --- | --- | --- | --- |
| C1 | One JVM argument, nothing permanently placed (OD-01) | First Motchi code verified before it runs | The missing piece is a trusted first component that verifies the exact bytes under Motchi's release policy. None found that the argument can reach. A temporary download is compatible with verify-before-execute once such a component exists. |
| C2 | A temporary loader is downloaded at start (OD-01 step 4) | No insecure remote code execution (OD-01) | The argument-reachable network routes checked either grant unauthenticated authority or trust a server or share without verifying the release. |
| C3 | Never suspended indefinitely; three recovery actions (OD-05) | A Java agent loaded directly from the network | A failed load aborts the JVM before any Motchi code can offer a choice. |

## Alternatives for the owner

Nothing is started without a decision.

| Alternative | What changes | Open points |
| --- | --- | --- |
| **A. Keep all requirements and wait** (default) | Nothing. S13 acceptance stays BLOCKED; all independent S09–S13 work continues. | No date for resolution. |
| **B. Named launchers integrate a verifier** that downloads the temporary loader | A requirement change needing the owner's approval and independent review: normal startup with one argument in any common launcher is replaced by behaviour of named launchers. A permanent Motchi starter shipped inside a launcher would also conflict with OD-01, so only a launcher-owned verifier could qualify. | Needs a third party to agree; none contacted, and contacting anyone needs approval. Their release and trust process; fewer launchers. |

Not offered: unauthenticated remote loading in any form (security), SMB over QUIC with Windows 10 dropped (see the route table), and the options the owner excluded on 2026-12-05.

## Host integration, independent of the above

It still needs: an approved interface for frames, input and surface facts; a decision on any class transformation or hook; a Runtime V1 game profile with steward review; an ADR-004 amendment for in-process native code; independent review. A proposal can be prepared and reviewed without a solved bootstrap, but no real game run happens before approval. The host-neutral parts (S13-A to S13-D) continue.
