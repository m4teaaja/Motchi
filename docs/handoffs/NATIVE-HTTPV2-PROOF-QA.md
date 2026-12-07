# Native HTTP V2 proof QA parity

**Disposition:** focused native QA package complete; no S06 product gate advanced. **Assigned branch:** `codex/native-httpv2-proof-qa`. **Tested source base:** `4d6752e722b7f7d757a0fc527868fd92f754b644`. Changes are isolated to the native QA subtree and this handoff. No shared contract, fixture, service, network client, OAuth flow, helper target, or shipping target was changed.

## Implementation and provenance

Added an independently authored test-only C++20 transcript composer following [HTTP V2](../../contracts/http/HTTP_V2.md) and the existing Go `HTTPV2Authenticator.proof` field order. Every field is encoded as a two-byte big-endian length and its original bytes; ASCII fields are kept byte-exact and non-ASCII is rejected. Challenge ID, nonce, state, public key, context, and signature inputs use strict canonical unpadded base64url decoding with exact decoded lengths. The CTest target composes the existing QA-only DPAPI `credential_store.*` implementation and is not linked into `motchi_provisioner` or a shipping graph.

The test reads the existing `contracts/http/fixtures/v2/proofs.json`; no golden or protocol code was copied or changed. It compares both Discord and refresh transcript hex and verifies each golden Ed25519 signature with its fixture public key. It then creates and reloads a key in a newly created disposable test-output root, signs and verifies one Discord and one refresh transcript, and confirms that the original signature fails after changing issuer, audience, operation, challenge ID, nonce, state, expiry text, embedded public key, or context. Negative checks reject a wrong decoded length, padded/noncanonical base64url, invalid alphabet, and a field exceeding the u16 length bound.

## Verification

**Focused CTest: PASS (1/1).** Final configure: **PASS**. Focused target compile/link: **PASS**. The first configure attempt failed before compilation because the shell command replaced the initialized MSVC `PATH`; rerunning with delayed PATH expansion succeeded. This was an invocation issue, not a source or test failure. No dependency was downloaded or installed.

Reproduction from the repository root, using the existing archives whose hashes match `client/provisioner/native-qa/dependency-lock.json`:

```powershell
cmake -S client/provisioner/native-qa -B out/httpv2-proof-qa/build -G Ninja `
  -DCMAKE_MAKE_PROGRAM="$env:MOTCHI_PINNED_NINJA" `
  -DCMAKE_BUILD_TYPE=Release `
  -DMOTCHI_SODIUM_ARCHIVE="$env:MOTCHI_SODIUM_ARCHIVE" `
  -DMOTCHI_NLOHMANN_ARCHIVE="$env:MOTCHI_NLOHMANN_ARCHIVE"
cmake --build out/httpv2-proof-qa/build --config Release --target native_http_v2_proof_qa_test --parallel 2
ctest --test-dir out/httpv2-proof-qa/build -R native_http_v2_proof_qa_test --output-on-failure
```

The fresh output directory was `out/httpv2-proof-qa/build/httpv2-proof-disposable-ba9343b4caf105ef57d80f95`. The test confirmed the directory did not exist before it created it. `git diff --check`: **PASS**.

**Local PE import/hardening check: PASS for this test executable.** `dumpbin /headers /loadconfig` reports x64, Guard CF with a populated 142-entry function table, CET-compatible metadata, ASLR and DEP. Its imports are `ADVAPI32.dll`, `CRYPT32.dll`, and `KERNEL32.dll`; no WinHTTP, WinINet, WinSock, or URLMon import is present. This is static image metadata/import evidence only, not runtime mitigation qualification.

| Evidence | SHA-256 |
| --- | --- |
| `out/httpv2-proof-qa/build/native_http_v2_proof_qa_test.exe` | `D0A829A7C143A37AC9FA7392B36CBCAFDA31405D80B6EF43E70D87D11E9919E9` |
| `out/httpv2-proof-qa/build.log` | `A6CC5FEFFB5AF562BB9B7E97B27AE0BC68768BEB372E69C15C7DE2DE595178D7` |
| `out/httpv2-proof-qa/ctest.log` | `61C47FE75DE0228B0053654451AD611FA17C465683A4D12C64DEF03C69810C0D` |
| `out/httpv2-proof-qa/pe-hardening.log` | `98BEB1D9F40C7688902534B8BDBA131785E5EBFC3DF98A2EDF823DB674AD82A2` |
| `out/httpv2-proof-qa/pe-imports.log` | `97FECB0EBFB12F8C5EC997437A7445ACA9B9504BE58279D2406DCEE7A0B017C0` |
| Existing golden fixture `contracts/http/fixtures/v2/proofs.json` | `66C9D83C4BEE5C8385B3EB840BE26BC229EAD858AD95CC89F5DE2E9209FF15A1` |

## Toolchain and input identity

Windows 11 Enterprise LTSC Evaluation, build 26100, x64; Visual Studio Build Tools 2022 toolset 14.44.35207, MSVC 19.44.35230.0, linker 14.44.35230.0, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, Release, C++20, static CRT. The pinned toolchain lock matches the executable identities below:

| Tool or dependency | Identity | SHA-256 |
| --- | --- | --- |
| MSVC x64 `cl.exe` | 19.44.35230.0 | `E87E78B3EF6580B75AEBDA843F8A22E874612D9F766344046551399F898EB226` |
| MSVC x64 `link.exe` | 14.44.35230.0 | `49A5DF25C3182A22684375B1D62A025016DEFFCCEA247894FE5CA2C85610C6A6` |
| CMake | 3.31.6-msvc6 | `6FE2E6431B45CF32B9B2F3E50A8EFAE046A2366EB34D0FB36DA027CF56102AEC` |
| Ninja | 1.12.1 | `FF29BCB5F547174BAE6B73C84278CCE9B674E8EBC2F3C3926AB21030B33F34B8` |
| libsodium MSVC archive | 1.0.22, pinned archive | `3E03A726FAC4BC09CB61D8F29D658EF7A5ECA0811DE59082130414F7CA2E4279` |
| nlohmann/json archive | 3.12.0, pinned archive | `42F6E95CAD6EC532FD372391373363B62A14AF6D771056DBFC86160E6DFFF7AA` |

Changed source SHA-256 values:

| File | SHA-256 |
| --- | --- |
| `client/provisioner/native-qa/CMakeLists.txt` | `5A42555D6653151CEE5271DA6B94CB1DEB8EDCAB75038CFDD65FB43DBEE3F50A` |
| `client/provisioner/native-qa/http_v2_proof_qa.hpp` | `E51F55D47879D589543AB26C839374F0807034B756B30D182511951B24C81125` |
| `client/provisioner/native-qa/http_v2_proof_qa.cpp` | `9B5D224294BB39551F991F59F90EC9150FD579A1579C3581EEAB85C95B8685F8` |
| `client/provisioner/native-qa/http_v2_proof_qa_test.cpp` | `E75E11C8A6E3DC0AE90ABA343B83AEF1E42BB1A9B8E6CBE3165D786BCE6EFF1A` |

## Limits and next step

This evidence is one local Windows host and a test-only signer/store composition. It does not establish HTTP behavior, provider parity or acceptance, enrollment, server acceptance, production authentication, native provider qualification, cutover, S06 acceptance, or runtime CFG/CET enforcement. Full native QA CTest was not run. Existing Go golden generation was not executed in this run; the checked-in shared golden transcript and signature vectors were consumed directly. The existing session gate and PLAN status remain unchanged.

Rollback: revert the single package commit; remove the ignored `out/httpv2-proof-qa/` run directory if desired. Next step: independent review of this exact commit and its focused evidence. No push or merge is part of this package.
