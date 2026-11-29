# Motchi contracts

Shared, versioned interfaces owned by the contract steward (S00). Contracts are data and declarations only: no implementation, I/O, origin, credential or environment. Every contract has golden fixtures and contract tests under `tests/contract/`.

| Contract | Version | Specification | Fixtures | Tests | Consumers |
| --- | --- | --- | --- | --- | --- |
| Runtime V1 (C ABI) | 1.0 | [runtime/RUNTIME_V1.md](runtime/RUNTIME_V1.md) | `runtime/fixtures/` layout and status goldens | C11 + C++20 (Windows MSVC, Linux GCC/Clang) | S01–S04, later approved host |
| Startup (transport-neutral) | 1.0 | [startup/STARTUP_V1.md](startup/STARTUP_V1.md) | `startup/startup-v1.json` | Go | S06, S08 |
| Startup pipe binding (dev/QA) | 1.0 | [startup/PIPE_V1.md](startup/PIPE_V1.md) | `startup/fixtures/pipe-v1/` frames and sessions | Go + C++ | S06, S08 |
| Service HTTP | 1.0.0 | [http/COMPATIBILITY.md](http/COMPATIBILITY.md), [openapi-v1.json](http/openapi-v1.json) | `http/fixtures/errors/` | Go | S06, S07 |
| Compatibility and signed target metadata | 1 | [compatibility/README.md](compatibility/README.md) | `compatibility/fixtures/target-custom/` | Go | S05, S06, S07, S11 |
| Artifact, evidence and channel assignment | 1 | [artifact/ARTIFACT_EVIDENCE_V1.md](artifact/ARTIFACT_EVIDENCE_V1.md) | `artifact/fixtures/` | Go | CI, S05, S11, S12 |

## Change process

1. Open an ADR amendment (ADR-003 runtime, ADR-004/007 startup, ADR-006 HTTP, ADR-005 compatibility and evidence) describing the change and its compatibility class.
2. The steward and every listed consumer review the diff, the new golden fixtures and the updated contract tests.
3. Minor changes are append-only and keep every existing fixture valid. A major change keeps the old major side by side until consumers migrate.
4. Merge the steward's branch before dependents resume. Feature branches never edit `contracts/`.

Regenerating the startup corpus (`MOTCHI_UPDATE_GOLDEN=1 go test ./tests/contract/startup/...`) is permitted only as part of such a reviewed change; the expected transcripts are hand-written in the test, not derived from the codec.
