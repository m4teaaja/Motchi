# MOT-004 whole-graph strict admission negatives

**Date:** 2026-12-04 (Europe/Berlin). **Branch:** `codex/mot-004-noncanonical-key-rework`. **Baseline:** `1a391e8856fb4e4a05afd2260e67f165bedad6f7`. **Scope:** synthetic differential test, this bounded run record, and the S09 handoff correction. Go verification, native verifier, policy, schemas, trust state, budgets, caps, release gates, and PLAN were not changed.

## Result

| Classification | Evidence |
| --- | --- |
| **PASS · Go fixture oracle** | Pinned Go 1.27.4 generated all 64 named vectors. The authorized timestamp key uses the 32-byte encoding `edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f`, which is little-endian `y = p` (`p = 2^255 - 19`) and is noncanonical. It rejects at `metadata/metadata`. The prior-root threshold shortfall rejects at `rotation/signature`. Both reject before target request, have no verified result, and preserve the exact oracle state. |
| **PASS · native differential fixture** | A fresh MSVC comparator matched all 64 complete metadata/state/payload results. The Go-launched test invoked the comparator for every vector, including the `y = p` key and prior-root rotation negatives; no native vector was skipped. |
| **PASS · scoped checks** | Focused release-policy/TUF tests and vet; PE ASLR, HEASLR, DEP, CFG, CET and static CRT; foundation path scan (946 inputs, zero violations); `git diff --check`. |
| **BLOCKED · native provider qualification/cutover** | This bounded fixture increment does not close aggregate work budget, durable trust-state, exact-package Q12, or authorized signer/inventory preflight. ADR-005 continues to select Go. |
| **NOT_RUN · product acceptance** | No helper launch, durable state, service, game, or release artifact was exercised. |

The previous run used `00` repeated 32 times as its alleged noncanonical key. That is the canonical encoding of `y = 0`, which may represent a small-order point; it did not support the noncanonical-encoding claim. This run replaces that fixture with the explicit 32-byte little-endian encoding of `p`, and confirms identical Go/native rejection behavior. The prior-root rotation assertion now explicitly requires `Verified == nil`, in addition to zero target requests and unchanged state.

The complementary successor-root threshold shortfall was already present. The additional prior-root shortfall and whole-root authorized-key admission cases remain synthetic differential evidence only; this does not change policy or provider qualification.

## Exact source and artifacts

| Item | SHA-256 |
| --- | --- |
| Changed Go test source `tests/security/release/tuf/native_parity_test.go` | `f9c5e8b04783ba216d69275ef7193645557b6056a1beea9a0964589e626949aa` |
| Go reference `release/policy/tuf/verify.go` (unchanged) | `72dbd6261f0ff2f632efeb5cc6bf763f721543cce29d64b0dba4695eb35dbc68` |
| Go strict admission `release/policy/tuf/ed25519.go` (unchanged) | `8840b13470f1a750db5c976f8a85e3fe5eecccce6b34f494db97386db37f50e9` |
| Native `metadata.cpp` (unchanged) | `d09e007cdf15bb901ef89bb4ee50fdd19e5f95b6c63572a8150e8e7b8bcd95c0` |
| Native `verifier.cpp` (unchanged) | `ac8eb14f922b33090a607573c120b5dc152f7f7cba48d5e2ac40fcf7b474c0d7` |
| Noncanonical public-key bytes (32-byte `y = p`) | `bd6174a7c16e1af07272966a9c071c8a3cf16b2726c50d672a09f60636b08901` |
| Fresh 64-vector corpus `out/mot004-noncanonical-key-rework/oracle-final.json` | `085d7e0ed9bfd503e515bbc54a0eacd7578cc67f542523762edb7569d4d2a6d5` |
| Fresh comparator PE | `0c6dce38e0994f2f3b0eea973c78701c6648e757c2c8ee773b3abb99310fab7a` |
| Go oracle generation log | `0473835b3066289ba7809a414f86d5467a2dfe1032c75705ff08439185fb44e0` |
| Go/native differential log | `4826ab8e9a041e19b7e1639e1d2decd6ddc2c0695d0fbae4c8e44093ab0f220c` |
| Direct native comparator log | `153a45089ba516dbbf4f0ce62fe8ae594057cee11910188dbc778a47407bd0bd` |
| Native clean-build log | `0045d8984baae713fd48c7a839955b40e51ded3400f53493a0ba00ec8abb9bcf` |
| Focused policy/TUF test log | `6be101f66f5f4dbee93331509e39ac3ea39bed6977ad7989a00c81bcf032de6e` |
| Vet status log (exit 0, no diagnostics) | `9ad4036c8eee75e5b7ee4b1344047cf771beb78531edfffd53d318ec3c39d0a8` |
| Foundation path scan log | `8790958c18383e2f7ebb5fb0039f8f1f04f333350f0e9c2956b275b61c0d5cfd` |
| PE hardening log | `8d4cfdce448f85d548b94af96a00a68cf78ea543cdf570bd50837616b0c9de28` |
| Pinned Go 1.27.4 executable | `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c` |
| MSVC `cl.exe` | `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226` |
| CMake 3.31.6 executable | `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec` |
| Ninja 1.12.1 executable | `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8` |
| libsodium 1.0.22 static library | `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9` |
| CMake-pinned `json.tar.xz` input | `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa` |

Focused security test stdout, vet status, path-scan output, PE-hardening output and native build output are retained under ignored `out/mot004-noncanonical-key-rework/`. The source and fixture hashes above identify the submitted test and exact generated corpus. The MSVC comparator was rebuilt from this worktree using the existing locked MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, libsodium 1.0.22, and CMake-pinned nlohmann/json 3.12.0 source. Tool executables and sodium library matched their pins; no dependency was installed.

## Reproduction

Use the pinned Go 1.27.4 executable with `GOTOOLCHAIN=local`, `GOWORK=off`, `GOFLAGS=-mod=readonly`, `GOPROXY=off`, and `GOSUMDB=off`. Generate the 64 vectors into `out/mot004-noncanonical-key-rework/oracle-final.json` with `MOTCHI_NATIVE_VERIFIER_CORPUS` set to its absolute path and `MOTCHI_NATIVE_VERIFIER_TEST_EXE` unset; build a fresh comparator with Ninja Release, verified libsodium paths/digest, and the existing verified nlohmann/json source; run the comparator against that corpus; then set `MOTCHI_NATIVE_VERIFIER_TEST_EXE` to that fresh binary, unset the corpus variable, and rerun the Go test to invoke native comparison on every vector.

Commands run:

- `go test -count=1 -timeout=120s -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf` (once for fresh oracle, once with native executable)
- `native_tuf_profile_test.exe <oracle.json>` (64 complete results matched)
- `go test -count=1 -timeout=120s ./release/policy/... ./tests/security/release/tuf`
- `go vet ./release/policy/... ./tests/security/release/tuf`
- `go run ./build/ci/foundation/foundationcheck paths -root . -git` (946 inputs, zero violations)
- `build/ci/foundation/check-pe-hardening.ps1 -Directory out/mot004-noncanonical-key-rework/native` (ASLR, HEASLR, DEP, CFG, CET and static CRT passed)
- `git diff --check`

## Handoff

Only the synthetic Go differential test changed behavior; native and Go verifier implementations and the active Go release path remain unchanged. No security policy decision or threshold was altered. Rollback is a scoped revert of the test, run record and S09 handoff correction. Fixture evidence is **PASS**; native provider qualification/cutover remains **BLOCKED**. Owner budget, durable state, Q12 and authorized signer/inventory preflight remain open. No PLAN update, push or merge is part of this assignment.
