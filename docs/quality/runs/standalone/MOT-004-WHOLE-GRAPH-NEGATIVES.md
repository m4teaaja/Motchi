# MOT-004 whole-graph strict admission negatives

**Date:** 2026-12-04 (Europe/Berlin). **Baseline:** `9fc47384ea4d795e3b2ea4aa49e28ef1e257ef9b`. **Scope:** synthetic differential cases in `tests/security/release/tuf/native_parity_test.go` and this run record. Go verification, native verifier, policy, schemas, trust state, budgets, caps, release gates, and PLAN were not changed.

## Result

| Classification | Evidence |
| --- | --- |
| **PASS · Go fixture oracle** | Pinned Go 1.27.4 generated all 64 named vectors. The new invalid authorized timestamp key rejects at `metadata/metadata`; the prior-root threshold shortfall rejects at `rotation/signature`. Both reject before target request, leave `Verified` nil where metadata is rejected, and preserve the exact oracle state. |
| **PASS · native differential fixture** | Fresh native comparator matched all 64 complete metadata/state/payload results. The Go-launched test executed the comparator and passed every named subtest, including both new negatives. |
| **PASS · scoped checks** | Go release-policy/TUF tests and vet, native PE hardening, foundation path scan (946 inputs, zero violations), and `git diff --check`. |
| **BLOCKED · native provider qualification/cutover** | This bounded fixture increment does not close aggregate work budget, durable trust-state, exact-package Q12, or authorized signer/inventory preflight. ADR-005 continues to select Go. |
| **NOT_RUN · product acceptance** | No helper launch, durable state, service, game, or release artifact was exercised. |

The other rotation negative already present at baseline covers successor-root threshold shortfall. This increment adds the complementary prior-root threshold failure. The invalid-key fixture is a validly signed synthetic root whose timestamp role binds a noncanonical Ed25519 public key; the repository rejects it as part of whole-root admission before fetching targets.

## Exact source and artifacts

| Item | SHA-256 |
| --- | --- |
| Changed Go test source `tests/security/release/tuf/native_parity_test.go` | `fe5ae91e4c642523ca9700c5c77c77735a36cdf37c3c79284341f096f816f46d` |
| Go reference `release/policy/tuf/verify.go` (unchanged) | `72dbd6261f0ff2f632efeb5cc6bf763f721543cce29d64b0dba4695eb35dbc68` |
| Go strict admission `release/policy/tuf/ed25519.go` (unchanged) | `8840b13470f1a750db5c976f8a85e3fe5eecccce6b34f494db97386db37f50e9` |
| Native `metadata.cpp` (unchanged) | `d09e007cdf15bb901ef89bb4ee50fdd19e5f95b6c63572a8150e8e7b8bcd95c0` |
| Native `verifier.cpp` (unchanged) | `ac8eb14f922b33090a607573c120b5dc152f7f7cba48d5e2ac40fcf7b474c0d7` |
| Fresh 64-vector corpus `out/mot004-whole-graph-negatives/oracle.json` | `4e97e32bde4e0e6265b1e16b73fb9ff2bdbaa5043498ef3b5cd0b30f639f7316` |
| Fresh comparator PE | `f8f2129ff036acfad127ec8109ac4f87f13162f66f200fd640b3c5c855d5913e` |
| CMake-pinned `json.tar.xz` input | `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa` |
| libsodium 1.0.22 static library | `44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9` |
| Go 1.27.4 executable | `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c` |
| MSVC `cl.exe` | `e87e78b3ef6580b75aebda843f8a22e874612d9f766344046551399f898eb226` |
| CMake 3.31.6 executable | `6fe2e6431b45cf32b9b2f3e50a8efae046a2366eb34d0fb36da027cf56102aec` |
| Ninja 1.12.1 executable | `ff29bcb5f547174bae6b73c84278cce9b674e8ebc2f3c3926ab21030b33f34b8` |

The native executable was freshly built from this worktree using the existing MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, and libsodium 1.0.22. The cached nlohmann/json source was reused only after its archive matched the CMake-pinned SHA-256 above. No tools or dependencies were installed. Captured local output is under ignored `out/mot004-whole-graph-negatives/`.

## Reproduction

From the worktree root, resolve the existing pinned Go/MSVC/libsodium locations as in the S12 qualification command. Set `GOTOOLCHAIN=local`, `GOWORK=off`, `GOFLAGS=-mod=readonly`, `GOPROXY=off`, and `GOSUMDB=off`. Generate the oracle without `MOTCHI_NATIVE_VERIFIER_TEST_EXE`, with `MOTCHI_NATIVE_VERIFIER_CORPUS=out/mot004-whole-graph-negatives/oracle.json`:

```powershell
go test -count=1 -timeout=120s -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
```

Configure and build `tests/security/standalone/native_tuf` with Ninja Release, the verified libsodium paths and digest, and `-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=<existing verified nlohmann_json-src>`. Run `native_tuf_profile_test.exe out/mot004-whole-graph-negatives/oracle.json`; it reports `PASS: 64 complete metadata/state/payload vectors match the Go oracle`.

Then set `MOTCHI_NATIVE_VERIFIER_TEST_EXE` to that fresh executable, unset `MOTCHI_NATIVE_VERIFIER_CORPUS`, and rerun the same `go test` command. The Go harness invoked the comparator for every vector; it did not skip native execution. Additional commands:

```powershell
go test -count=1 -timeout=120s ./release/policy/... ./tests/security/release/tuf
go vet ./release/policy/... ./tests/security/release/tuf
go run ./build/ci/foundation/foundationcheck selftest
go run ./build/ci/foundation/foundationcheck paths -root . -git
git diff --check
```

Run `build/ci/foundation/check-pe-hardening.ps1 -Directory out/mot004-whole-graph-negatives/native` inside the initialized MSVC x64 developer environment. It passed ASLR, HEASLR, DEP, CFG, CET and static CRT checks.

## Handoff

Only the synthetic Go differential test changed behavior; native and Go verifier implementations and the active Go release path remain unchanged. No security policy decision or threshold was altered. Rollback is a scoped revert of this test and its run/handoff records. Next action is independent review and CI on the exact committed SHA. Owner budget, durable state, Q12 and authorized signer/inventory preflight remain open; provider qualification stays **BLOCKED**.
