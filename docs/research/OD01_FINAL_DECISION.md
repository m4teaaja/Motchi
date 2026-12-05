# OD-01 final decision · 5 December 2026

> Independent investigation by the reviewing model (gpt-6.2-sol) on 2026-12-05 at the owner's order, desk analysis only. The lead made the local links repository-relative and did not re-verify the external pages. It supersedes the route survey in [OD01_BOOTSTRAP_ALTERNATIVES.md](OD01_BOOTSTRAP_ALTERNATIVES.md). The investigation is closed.

**Verdict: No. No supported and trustworthy route meeting all of OD-01 is documented or demonstrated for the current target.** The overall finding is **(3) not demonstrated**. Specific routes are impossible under their documented contracts or prohibited by the security requirements. There is no single bounded step that can close the remaining gaps. **Recommendation: keep OD-01 unchanged, close this investigation, and ship no in-game integration for now.** [Owner decisions][owner] · [Open decisions][open] · [S13 handoff][s13]

## Binding requirements

OD-01 requires “no permanent installation and no additional end-user setup,” “The user configures one JVM argument,” and “The user starts Minecraft normally through any launcher.” Startup is temporarily suspended while a secure, supported bootstrap downloads and starts a temporary loader. The loader authenticates, selects, provisions, verifies and initializes. Minecraft then continues normally, the loader exits, temporary files are cleaned up, and Motchi remains operational for the session. OD-07 sets the target at Windows 10 and 11 x64, Minecraft 26.3, Java 25 and common launchers, with support claims limited to evidenced configurations. The 5 December order also excludes a manually placed starter file, additional installation and an own launcher. [OD-01 and OD-07][owner] · [5 December direction][s13]

OD-05 requires current entitlement checks even with Remember Me, exactly **Retry**, **Continue without Motchi** and **Exit** on recoverable startup failures, and no indefinite JVM suspension. OD-12 requires a fresh authorized runtime download and verification on every startup, no persistent runtime cache, and cleanup subject to OS constraints. Release roots, rollback floors and device credentials have separate lifecycles. [OD-05 and OD-12][owner] · [ADR-004][adr4] · [ADR-005][adr5]

| Security rule | Binding wording used in the classifications |
|---|---|
| **S1 · First execution and exact bytes** | “Verify release before executing any owned artifact. Trusted install, TLS identity, root and artifact assurance remain separate.” ADR-005 adds “Initial root is independently distributed.” The threat model requires binding “verified full bytes and executable identity to activation.” [AGENTS.md][agents] · [ADR-005][adr5] · [Threat model, Download and process boundaries][threat] |
| **S2 · Startup authority and host** | “No debugger exposure, insecure remote debugging or code-execution mechanism, injection, arbitrary remote execution, concealment, capture suppression, implicit replacement startup or unapproved game hooks.” The threat model’s B-1 closure applies these prohibitions to product, QA and staging. [AGENTS.md][agents] · [Threat model, B-1][threat] · [ADR-007, 29 November amendment][adr7] |

## What the record establishes

- **The historical JDWP no-go holds.** The stock socket transport’s fixed handshake grants debugger authority without authenticated peer identity. The exact historical option also lacks a supported application entry. The reported non-loopback run used the same host. Refusal timing and observed progress after disconnect establish neither a universal startup deadline nor reliable authorization. A distinct-host result could change connectivity evidence only. ADR-007’s amendment retains the exact argument and zero-write question as historical evidence. Reference ADR-001 (reference B `docs/poc/ADR-001-CANONICAL-BOOTSTRAP.md`) · Independent review (reference B `docs/poc/INDEPENDENT_BOOTSTRAP_REVIEW.md`) · Remote feasibility (reference B `docs/REMOTE_JDWP_FEASIBILITY.md`) · [Oracle JDWP][jdwp] · [ADR-007][adr7]
- **The downstream proofs remain valid in their own scopes.** The staged Java PoC used a separately trusted verifier and demonstrated authorized, verified Java provisioning on its reference host. Its mutable staging paths still limited verification-to-launch assurance. The separate 02G run used a hash-pinned DLL and research-only hooks on one profile. It demonstrated native overlay behavior, without demonstrating verified native provisioning or an approved Runtime V1 game host. Reference final report, §§7–18, 29–35 and F-07 (reference B `docs/poc/FINAL_REPORT.md`) · [Native game findings][native] · Earlier feasibility review (branch `docs/OD01-feasibility`)
- **The previous option survey was too broad in three places.** Some `-D` properties name classes that Java instantiates, and `java.security.properties` can read configuration from a URL. HotSpot also has documented error-triggered command options. Finally, a missing or broken startup agent can abort before Motchi can offer recovery, while an agent that has already started can handle its own downstream failures. Java 25’s restricted native-access default is **warn**, so native access is a deployment-policy question for a future approved host as well as a compatibility question. [Previous survey][alternatives] · Earlier supported-host decision (branch `codex/s13a-supported-host-decision`) · [ClassLoader][classloader] · [Security properties][secprops] · [Java command][java] · [Instrumentation][instrument] · [Restricted methods][restricted]
- **The historical fileless verdict has narrow scope.** Its filesystem observations were sampled, and its supported native loading results concern file-backed routes in the tested setup. A file required at load time need only exist by that time. Current OD-01 explicitly permits temporary files and processes. The unresolved question is who securely fetches, verifies and starts the first component. Fileless feasibility (reference B `docs/FILELESS_FEASIBILITY.md`) · JVM compatibility (reference B `docs/JVM_COMPATIBILITY.md`) · Secure alternatives (reference B `docs/SECURE_ALTERNATIVES.md`) · [OD-01][owner]

## Classification and limits

**1** means technically impossible for the stated route under the specified contract or assumptions. **2** means prohibited by the cited security rule, irrespective of feasibility. **3** means a necessary capability or acceptance proof is missing. Where a route also needs excluded setup, that is an OD-01 deployment conflict.

The narrow impossibility result has two premises. First, the reachable startup behavior only interprets configuration, resolves names or paths, or delegates execution, with no trusted operation that authenticates the proposed first loader before transferring control to it. Second, the delivery source can substitute the loader and any verification data obtained solely from that source. Under those premises, the first loader cannot establish independent authenticity by checking itself after it starts. An untrusted origin can substitute a consistent loader, key and signature. This reasoning rules out the documented routes with those semantics. It leaves open a genuine trusted verifier reached by the argument. [AGENTS.md][agents] · [Threat model, Assets and trust boundaries][threat] · [ADR-005][adr5]

An independently authenticated argument could carry a digest, public key or root material. It could also carry verifier logic if an already trusted, supported interpreter were reached during normal startup and the logic itself met first-execution policy. The missing capability is the interpreter or verifier **at that startup boundary**, with exact-byte handoff and bounded recovery. Windows `CreateProcessW` caps the **entire** command line at 32,767 characters including the terminator. That constrains large inline payloads, especially after launcher arguments and quoting, but cannot rule out a short pin or compact logic. Argument files move content off the command line and inherit the file’s trust problem. [CreateProcessW][createprocess] · [Java argument files][argfiles] · [Threat model][threat]

### Java 25 and HotSpot

| Route | Classification and decisive limit |
|---|---|
| `@argfile`, `--disable-@files` | **1** as an authenticated fetch-and-start route. The documented grammar expands a named text file into arguments. It supplies neither URL fetching nor release verification. One input token can expand to several effective options. Granting access through a network filesystem leads to the remote-file case below. [Argument files][argfiles] |
| `-XX:VMOptionsFile`, legacy `-XX:Flags` and `.hotspotrc` | **1** for the documented options-file facility, which reads VM options and supplies no authenticated execution boundary. **3, unverified** for the exact JDK 25 support and availability of the legacy spellings across vendor builds. Even granting a legacy flags-file reader, that would establish only another configuration source. [Java command, advanced runtime options][java] |
| `-javaagent`, `-agentpath`, `-agentlib`, executable-JAR `Launcher-Agent-Class` | **1** for zero-preplacement first entry using these selectors alone. They require a resolvable JAR or library, or the selected executable JAR. Direct loading of delivery-controlled bytes is **2/S1**. JAR entry signature checking does not validate the signer’s certificate trust or substitute for release policy. Direct Java-agent startup failure can abort before recovery UI exists. [Java command][java] · [Instrumentation][instrument] · [JVMTI][jvmti] · [JarFile][jarfile] |
| Class path, boot class path, module path and module controls | **1** using their documented semantics. Paths, manifest dependencies and module options such as add, patch, upgrade, opens and exports change lookup, resolution or access. They supply no first-loader verification or recovery controller. Selecting another main, module, executable JAR or source file changes the startup target. Implicit replacement is **2/S2**. [Java command][java] · [JAR specification][jarspec] · [AGENTS.md][agents] |
| `java.system.class.loader` and other provider or factory class selectors | **1** as standalone bootstraps. The system-loader hook constructs a class discoverable by the default loader. Logging, URL protocol handlers, security providers and XML factories likewise resolve implementations through their respective lookup mechanisms. A class name supplies neither implementation bytes nor independent provenance. The default RMI loader in Java 25 ignores the remote codebase argument. [ClassLoader][classloader] · [LogManager][logmanager] · [URL][url] · [Provider][provider] · [JAXP][jaxp] · [RMIClassLoader][rmi] |
| `java.security.properties`, JAAS, TLS trust settings and legacy Security Manager policy | **1** for complete bootstrap under the documented contracts. URL-backed configuration is real. It configures security services or login, and provides no OD-01 loader verification and lifecycle. Java 25 permanently disables the Security Manager and no longer supports its policy properties. Using remote configuration to choose executable content without independent release verification is **2/S1**. [Security properties][secprops] · [JAAS guide][jaas] · [Security Manager][secmanager] · [Threat model][threat] |
| `-XX:OnError`, `-XX:OnOutOfMemoryError` | **1** as reliable normal-startup gates. Their triggers are a fatal VM error or an actual VM-reported OOM, respectively. Neither supplies a supported pre-main hold, recovery and continuation contract. The ability to run command text refutes a blanket claim that VM flags cannot invoke commands. Turning diagnostics into an unauthenticated execution or replacement-startup path is **2/S1–S2**. [Java command, advanced runtime options][java] · [ADR-007][adr7] |
| CDS and AOT, including archive creation and assembly | **1** under their documented contracts. They consume or produce optimization files for a particular application, JDK and platform. AOT assembly can start a second JVM, whose supported role is cache assembly. Compatibility checks and fallback without a cache supply no release verification, loader invocation or OD-05 controller. Using an unverified archive to introduce executable content is **2/S1**. [Java command, CDS and Ahead-of-Time Cache][java] |
| Other config and diagnostic options | **1** under their documented semantics. Compiler command and directive files, JFR settings, logging, heap dumps and error files direct compilation, recording or output. They define no OD-01 execution gate. A vulnerability or undocumented behavior would supply no supported contract. [Java command][java] · [ADR-007][adr7] |
| `JDK_JAVA_OPTIONS`, `JAVA_TOOL_OPTIONS`, `CLASSPATH`, other `JDK_` or `JAR_` variables | **1** as a sole JVM-argument route. The launcher and VM read inherited environment inputs. Setting them separately is extra setup. `JDK_JAVAC_OPTIONS` belongs to the compiler, and `JDK_AOT_VM_OPTIONS` to cache assembly. **3, unverified** for any additional vendor-specific `_JAVA_OPTIONS` or `JAR_` spelling as a portable Java 25 contract. Even if accepted, an inherited variable still needs a producer. [Java command][java] · [JVMTI][jvmti] · [javac][javac] · [jar][jarcmd] |
| JDWP and other debugging transports, JMX, Attach, JNI and FFM | Stock inbound and outbound JDWP and a tunneled debugger used for entry are **2/S2**. JMX, including authenticated management, has **1** for the required loader lifecycle under its documented management contract. Attach requires an already-running caller. JNI/FFM require executing code to invoke them. They are **1** as first-entry mechanisms through the sole argument, and injection or unapproved hooks are **2/S2**. [JPDA][jpda] · [JDWP][jdwp] · [JMX][jmx] · [Attach API][attach] · [Restricted methods][restricted] · [Threat model][threat] |

### Windows and the common launchers

| Route | Classification and decisive limit |
|---|---|
| SMB/UNC, Kerberos and UNC hardening, SMB over QUIC, WebDAV | **1** for independent artifact verification through the share alone. Even authenticated transport leaves verification and exact-file activation to a separate caller. Direct execution of share-controlled content is **2/S1**. Guest access depends on policy and edition, hardened access requires established trust, SMB over QUIC’s desktop client is Windows 11, and WebDAV’s deprecated WebClient is off by default. [SMB guest policy][guest] · [SMB hardening][smbhard] · [SMB over QUIC][quic] · [Windows deprecations][deprecated] |
| WinHTTP/BITS, PowerShell, WinVerifyTrust, process and DLL loading | **1** as an end-to-end route from the sole argument. These supply transfer, scripting, trust checking or activation to an existing caller. No cited JVM startup contract wires them together with independently authenticated root policy, exact-byte handoff and OD-05. Launching delivery-controlled code before verification is **2/S1**. [WinHTTP][winhttp] · [BITS][bits] · [Authenticode cmdlet][authenticode] · [WinVerifyTrust][wintrust] · [CreateProcessW][createprocess] · [LoadLibraryExW][loadlib] |
| App Control, MSIX/App Installer, URI handlers, scheduled tasks and image execution settings | **1** as stock JVM-option routes. App Control can enforce a deployed publisher or hash policy. Package deployment, registered handlers, scheduled tasks and system image settings require their own platform setup or caller. They provide no shared JVM-field contract. Installation or separate configuration conflicts with OD-01. Debugger-based or implicit replacement startup is **2/S2**. [App Control][appcontrol] · [MSIX][msix] · [URI activation][uri] · [Task Scheduler][tasks] · [GFlags][gflags] |
| Official Minecraft Launcher | **1** for a verifier through the documented field. Mojang documents JVM arguments under the installation’s **More Options** and demonstrates a heap option. Arbitrary-token forwarding, filtering, quoting and field limits are **3, unverified**. [Mojang Launcher help][mojang] |
| Prism Launcher | **1** for a verifier through the documented Java arguments field. Prism documents pre-launch and wrapper commands as separate settings. The historical single-profile observations establish limited forwarding only. Exact forwarding across relevant versions and options is **3, unverified**. [Prism Java settings][prism] · [Prism custom commands][prismhooks] · Reference compatibility, §3 (reference B `docs/JVM_COMPATIBILITY.md`) |
| Modrinth App | **1** for a verifier through the documented instance Java arguments field. Vendor release notes distinguish Java arguments, environment settings and Launch hooks. Exact filtering, quoting and sandboxed launch behavior for a qualifying token are **3, unverified**. [Modrinth App settings][modrinth] · [Modrinth App changelog][modchanges] |
| CurseForge | **1** for a verifier through the documented Additional Arguments field. CurseForge documents global and profile controls and both delegated Minecraft Launcher and direct CurseForge modes. Identical argument handling across those modes is **3, unverified**. [CurseForge Minecraft settings][curse] |
| Existing launcher hooks, custom profiles and mod-platform entry points | **1** for the exact stock one-argument flow. Separate hooks, profiles and installed mod artifacts require additional setup. The prior Fabric and NeoForge assessment supplies possible host interfaces under a different footprint. First-byte trust, the approved native host and complete lifecycle remain **3**. An unapproved transformation or game hook is **2/S2**. [Prism custom commands][prismhooks] · Earlier supported-host decision (branch `codex/s13a-supported-host-decision`) · [S13 handoff][s13] |

### What remains unproved

| Missing proof · category 3 | Can it be obtained under the current constraints? |
|---|---|
| **Trusted first entry.** A supported facility reached by the one argument that applies independent root policy, verifies the first loader and binds those exact bytes to execution. | No qualifying facility was identified. A future built-in launcher, game or platform implementation could supply it, but would require actual upstream delivery or agreement. A launcher-specific change to the startup contract also requires an owner decision. An isolated forwarding test would only verify parsing. [ADR-004][adr4] · [ADR-005][adr5] · [S13 handoff][s13] |
| **Host and complete startup.** Approved Runtime V1 game profile, frame/surface/input/shutdown facts, exact-byte native loading, bounded recovery and unattended behavior, repeat starts, temporary cleanup and session-long overlay across the claimed matrix. | Safe validation is possible in principle after a concrete supported host and entry are cleared and independently reviewed. A host/profile decision and steward review are required. The retained evidence supplies no basis to begin game validation, and no single test closes the combined gaps. [S13 handoff][s13] · [ADR-004][adr4] · [ADR-007][adr7] · [Native game findings][native] |
| **Undocumented parser and legacy flag details.** Exact availability and pass-through by build and launch mode. | Some details could be verified safely in isolation without third-party agreement or a policy change. A positive result would establish option delivery only. It cannot change the first-entry or host verdict. [Java command][java] · [Launcher documentation above](#windows-and-the-common-launchers) · Earlier feasibility review (branch `docs/OD01-feasibility`) |

## Closing decision matrix

For both options, **S13 game acceptance, Q14/Q15 game lanes, canonical Stage 0/G2 and canonical G4 remain BLOCKED**, with the canonical path **NO-GO**. Reference G3/G4 remain separately **BLOCKED**. Production distribution remains **NO-GO**. The previously approved standalone and host-neutral work retains its existing scope. [PLAN][plan] · [ADR-007][adr7] · [S13 handoff][s13]

| Owner option | Exact OD-01 wording affected and user experience | Security and residual risk | Dependency, effort and reversibility |
|---|---|---|---|
| **A · Keep everything and ship no in-game integration for now. Recommended.** | No wording changes. Users launch Minecraft as usual. There is no Motchi in-game startup, overlay or ClickGUI. | Existing controls remain enforceable in their approved scopes. Residual risk is product scope and schedule. | No new third-party dependency. No implementation effort for this decision. No user migration or removal. Reversible by a later explicit decision or by qualifying evidence for OD-01 as written. [Owner decisions][owner] · [S13 handoff][s13] |
| **B · Authorize a named existing launcher’s built-in verified startup flow, conditional on vendor agreement.** | Replace “The user configures one JVM argument” with a launcher-native opt-in and narrow “through any launcher” to named, qualified launchers. For a pre-spawn design, revise “Minecraft startup is temporarily suspended” and “Minecraft continues its normal startup” so the launcher holds Play before spawning Minecraft, then starts it normally. The regular vendor launcher supplies the feature without a Motchi installer or permanent Motchi starter. | Require a vendor-owned verifier or a trusted facility it invokes, independent Motchi release trust, exact-byte verification before use, all three recovery actions, and fresh authorized runtime delivery. Residual risks include vendor update trust, root rotation, local substitution, startup availability and the separate game-host boundary. | Requires owner approval and vendor agreement, plus supported host review. **High effort**, dependent on vendor delivery. Reversible by withdrawing launcher support and disabling opt-in, subject to the vendor’s rollout controls. The gates above remain blocked until the revised flow and host pass. [OD-01, OD-05 and OD-12][owner] · [Prior alternatives][alternatives] · [ADR-004][adr4] · [ADR-005][adr5] |

**Rejected routes**

- **Debugger-driven startup, including outbound or tunneled JDWP** gives debugger authority to the bootstrap path and violates **S2**. [Threat model, B-1][threat]
- **Direct execution of unauthenticated remote code or delivery-controlled configuration that selects it** violates **S1**, including when the transport authenticates the server. [AGENTS.md][agents] · [ADR-005][adr5]
- **Injection, unapproved hooks, implicit replacement startup, concealment or capture suppression** violate **S2**. [AGENTS.md][agents] · [ADR-007][adr7]

This review used the supplied records and official documentation. Launcher and vendor behavior marked unverified was assessed from documentation only. No bootstrap, JVM, game or launcher was executed, loaded or probed.

[owner]: ../OWNER_DECISIONS.md
[open]: ../OPEN_DECISIONS.md
[agents]: ../../AGENTS.md
[plan]: ../../PLAN.md
[s13]: ../handoffs/S13.md
[adr4]: ../architecture/decisions/ADR-004-loader.md
[adr5]: ../architecture/decisions/ADR-005-release.md
[adr7]: ../architecture/decisions/ADR-007-startup.md
[threat]: ../security/THREAT_MODEL.md
[alternatives]: OD01_BOOTSTRAP_ALTERNATIVES.md
[native]: NATIVE_GAME_INTEGRATION_FINDINGS.md

[java]: https://docs.oracle.com/en/java/javase/25/docs/specs/man/java.html
[argfiles]: https://docs.oracle.com/en/java/javase/25/docs/specs/man/java.html#java-command-line-argument-files
[javac]: https://docs.oracle.com/en/java/javase/25/docs/specs/man/javac.html
[jarcmd]: https://docs.oracle.com/en/java/javase/25/docs/specs/man/jar.html
[jarspec]: https://docs.oracle.com/en/java/javase/25/docs/specs/jar/jar.html
[jarfile]: https://docs.oracle.com/en/java/javase/25/docs/api/java.base/java/util/jar/JarFile.html
[instrument]: https://docs.oracle.com/en/java/javase/25/docs/api/java.instrument/java/lang/instrument/package-summary.html
[jvmti]: https://docs.oracle.com/en/java/javase/25/docs/specs/jvmti.html
[classloader]: https://docs.oracle.com/en/java/javase/25/docs/api/java.base/java/lang/ClassLoader.html#getSystemClassLoader()
[logmanager]: https://docs.oracle.com/en/java/javase/25/docs/api/java.logging/java/util/logging/LogManager.html
[url]: https://docs.oracle.com/en/java/javase/25/docs/api/java.base/java/net/URL.html
[provider]: https://docs.oracle.com/en/java/javase/25/docs/api/java.base/java/security/Provider.html
[jaxp]: https://docs.oracle.com/en/java/javase/25/docs/api/java.xml/module-summary.html
[rmi]: https://docs.oracle.com/en/java/javase/25/docs/api/java.rmi/java/rmi/server/RMIClassLoader.html
[secprops]: https://docs.oracle.com/en/java/javase/25/security/security-properties-file.html
[jaas]: https://docs.oracle.com/en/java/javase/25/security/java-authentication-and-authorization-service-jaas-reference-guide.html
[secmanager]: https://docs.oracle.com/en/java/javase/25/security/security-manager-is-permanently-disabled.html
[restricted]: https://docs.oracle.com/en/java/javase/25/core/restricted-methods.html
[jpda]: https://docs.oracle.com/en/java/javase/25/docs/specs/jpda/conninv.html
[jdwp]: https://docs.oracle.com/en/java/javase/25/docs/specs/jdwp/jdwp-spec.html
[jmx]: https://docs.oracle.com/en/java/javase/25/management/monitoring-and-management-using-jmx-technology.html
[attach]: https://docs.oracle.com/en/java/javase/25/docs/api/jdk.attach/com/sun/tools/attach/VirtualMachine.html
[createprocess]: https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw
[loadlib]: https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw
[guest]: https://learn.microsoft.com/en-us/windows-server/storage/file-server/enable-insecure-guest-logons-smb2-and-smb3
[smbhard]: https://learn.microsoft.com/en-us/windows-server/storage/file-server/smb-interception-defense
[quic]: https://learn.microsoft.com/en-us/windows-server/storage/file-server/smb-over-quic
[deprecated]: https://learn.microsoft.com/en-us/windows/whats-new/deprecated-features
[winhttp]: https://learn.microsoft.com/en-us/windows/win32/api/winhttp/
[bits]: https://learn.microsoft.com/en-us/windows/win32/bits/background-intelligent-transfer-service-portal
[authenticode]: https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.security/get-authenticodesignature?view=powershell-5.1
[wintrust]: https://learn.microsoft.com/en-us/windows/win32/api/wintrust/nf-wintrust-winverifytrust
[appcontrol]: https://learn.microsoft.com/en-us/windows/security/application-security/application-control/app-control-for-business/appcontrol-and-applocker-overview
[msix]: https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/msix-windows10-windows11
[uri]: https://learn.microsoft.com/en-us/windows/apps/develop/launch/handle-uri-activation
[tasks]: https://learn.microsoft.com/en-us/windows/win32/taskschd/task-scheduler-start-page
[gflags]: https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/gflags-overview
[mojang]: https://help.minecraft.net/hc/en-us/articles/39083573916941
[prism]: https://prismlauncher.org/wiki/help-pages/java-settings/
[prismhooks]: https://prismlauncher.org/wiki/help-pages/custom-commands/
[modrinth]: https://modrinth.com/news/changelog/app/0.23.2
[modchanges]: https://modrinth.com/news/changelog/?filter=app
[curse]: https://support.curseforge.com/support/solutions/articles/9000218572
