# Planned repository layout

The current workspace contains planning and Git configuration. The paths below are reserved for implementation. P0 owns the first buildable repository and dependency checks.

| Directory | Ownership and public interface | Permitted dependencies and reverse constraints | Artifact and tests |
| --- | --- | --- | --- |
| `contracts/runtime/` | Contract steward. C Runtime V1 header, layout and status spec | Standard C types. No dependency on implementation, JVM, OS SDK, service or policy. | Public header, C/C++ compile and layout fixtures |
| `contracts/startup/` | Contract steward with security reviewer. Transport-neutral provisioning states, cancellation, errors and candidate schema, with isolated QA pipe framing | Data schemas only. Core runtime and service do not import it. | Golden C++/Go compatibility frames and malformed corpus |
| `contracts/http/` | Contract steward with service owner. Service HTTP v1, error schema and compatibility rules | Data-only OpenAPI and fixtures. UI gets sanitized results through startup schema. | API contract and cross-language tests |
| `contracts/compatibility/` | Contract steward. Profile fields and signed target custom metadata schema | Data-only schema with one allowed-value namespace. Service routes do not interpret native input mappings. | Valid/invalid metadata corpus and schema checks |
| `client/platform/windows/` | Native platform owner. Clock, UTF, safe path/child handles, diagnostics interfaces, RAII wrapper | Windows SDK and low-level primitives. No runtime, shell, release or hooks. | Static lib, synthetic handle/path tests |
| `client/runtime/{core,model,config}/` | Model owner. Settings, modules, presets, config persistence, local notification data, immutable sample interface | Runtime contract and platform basics. No renderer dependency in model. Shell, verifier and service do not link runtime. | Native static libs, settings and config tests |
| `client/runtime/{ui,clickgui}/` | UI owner. Widgets, layers, themes, animation, input focus and design | UI primitives consume the native model, shared runtime core and renderer draw-list public surface. No provisioning, host interop, service or keys. | Native static libs and geometry, animation, screenshot tests |
| `client/runtime/{gfx,overlay}/` | Renderer owner. D3D/DComp and scheduler. Overlay composition root connects UI and model | Graphics backend consumes platform, shared runtime core and its own draw primitives. Overlay may compose UI, model and graphics. Neither depends on auth, Java or environment policy. | Native static libs, shaders and GPU lifecycle harness |
| `client/host/{common,standalone}/` | Host owner. Scoped capture and surface lease, runtime orchestration, standalone entry | Runtime contract, native platform and runtime static target at executable composition root. Runtime cannot import host. | Owned runtime application and test harness executable; no production adapter by default |
| `client/host/minecraft/` | Later approved host owner. Profile mapping and host lifecycle | Created only after host path approval. Interface-level Runtime V1 mapping. No provisioning inside callbacks. | Packaging decision gated; isolated Prism QA |
| `client/startup/` | Startup owner. Development/QA Win32 shell/controller and accessible form | Startup contract and platform Windows. No runtime headers in presentation, no network clients. | Shell executable, UI automation and controller races |
| `client/provisioner/` | Provisioning owner. Standalone Go helper, authenticated HTTPS, policy, transfer and trust transaction. Keep policy and flow independent of process transport | Startup, compatibility and HTTP contracts and release policy. Never links GUI/runtime or server internal code. | Provisioner executable, protocol and end-to-end negative tests |
| `release/{policy,repository,packaging}/` | Trust owner for public policy/conformance and promotion; build owner for packaging after freeze | Official TUF implementation and shared declarations. Keys externally held, signer and tooling excluded by construction from client. | Environment-specific policy, offline tooling, SBOM/provenance |
| `service/{identity,provisioning,storage,cmd}/` | Service owner. Identity, admission, authorization, API and DB migrations | HTTP schema and read-only release catalog interfaces. Internal packages private. No client or release signing dependency. | Go/Linux service and migration bundle; DB/overload tests |
| `infra/{local,test,staging,production}/` | Operations owner. Reproducible environment, secret references, quotas, monitoring and recovery | Consumes reviewed artifacts and migrations, never source internals. Production deferred. | Config specifications, deployment definitions and restore tests |
| `.github/` | S00 owns PR/main CI, templates and dependency policy. S11 owns release-specific workflows after the foundations freeze. | Read-only PR checks, pinned external Actions and authorized isolated release jobs. Shipping binaries have no dependency. | Named CI gates and workflow audit evidence |
| `build/{toolchains,ci}/` | Build owner. Toolchain locks and packaging gate wiring | Reads allowlisted first-party build inputs. Build output goes under ignored `out/`. | Target declarations and clean-build logs |
| `tests/{contract,unit,integration,security,game-qa,performance,visual}/` | Producer by feature scope, QA owner controls cross-product matrices | Tests depend on public surfaces and isolated fixture adapters only. No shipping target can depend on test trees, fake credentials or test keys. | Evidence and test binaries, isolated from distribution |
| `docs/` | Plan steward, each workstream owns its handoff | Architecture/ADRs/quality, runs and handoffs. General access plus restricted evidence storage where needed. | Planning, release runbooks and sanitized audit evidence |

```mermaid
flowchart TD
  Shell --> WinPlatform["Win32 platform"]
  Shell --> Startup["Startup protocol"]
  Provisioner --> Startup
  Provisioner --> HTTP["HTTP interface"]
  Service --> HTTP
  Provisioner --> ReleasePolicy["TUF policy and target schema"]
  Service --> Inventory["Release inventory read side"]
  Inventory --> ReleasePolicy
  Standalone --> ABI["Runtime V1"]
  Standalone --> Overlay
  HostAdapter["Future approved game adapter"] -.-> ABI
  Overlay --> ABI
  Overlay --> ClickGUI
  Overlay --> Gfx["DirectComposition / D3D12"]
  ClickGUI --> DrawList
  ClickGUI --> RuntimeCore["Shared native primitives"]
  ClickGUI --> Model["Settings / modules / config"]
  Gfx --> DrawList
  Gfx --> RuntimeCore
  Model --> RuntimeCore
  Gfx --> WinPlatform
  Model --> WinPlatform
```

CI gates import and link direction. Prevent production dependencies on fixture namespaces, reverse shell-to-runtime imports, networking from rendering/input, cross-service imports into runtime, direct auth access from delivery routes and editable network-origin configuration in shipping builds. Release keys and service credentials never enter the checkout. Separate signing and delivery jobs from deterministic build jobs. Tests compile production objects and add separately linked fixtures where needed.

C++ follows C++20, RAII, owned handles, explicit status, span and thread affinity. Avoid work or allocations on idle/frame callback paths. Go follows gofmt, context deadlines, opaque typed errors, bounded goroutines and standard interfaces at true component boundaries. SQL uses versioned migrations and transaction-owned consistency. JSON is schema-validated with byte/count/field bounds and duplicate rejection in security-sensitive objects. A change to public contracts requires ADR and versioned fixtures, and review from producer and consumer before merge.
