# Native HTTP V2 proof QA parity

**Disposition:** focused native QA package complete; no S06 product gate advanced. **Assigned branch:** `codex/native-httpv2-proof-qa`. **Original source base:** `4d6752e722b7f7d757a0fc527868fd92f754b644`. Final reviewed source commit: `90e520abba3baeae0cae938a56597c1de7b03fe7`; integrated at candidate merge `e76df1dcb6010f4b49dea2cb87b6409528c48477`. Changes remain isolated to the native QA subtree and this handoff. No shared contract, fixture, service, network client, OAuth flow, helper target, or shipping target was changed.

## Implementation and provenance

Added an independently authored test-only C++20 transcript composer following [HTTP V2](../../contracts/http/HTTP_V2.md) and the existing Go `HTTPV2Authenticator.proof` field order. Every field is encoded as a two-byte big-endian length and its original bytes; ASCII fields are kept byte-exact and non-ASCII is rejected. Challenge ID, nonce, state, public key, context, and signature inputs use strict canonical unpadded base64url decoding with exact decoded lengths. The CTest target composes the existing QA-only DPAPI `credential_store.*` implementation and is not linked into `motchi_provisioner` or a shipping graph.

The test also matches the Go `tests/contract/http/v2_proof_test.go::proofContext` derivations: SHA-256 of exact verifier bytes for Discord, and SHA-256 of the strictly decoded predecessor token bytes for refresh. Both derived contexts match the fixture context; changing either source changes the digest, and malformed, padded, wrong-length predecessor encodings are rejected. The test reads the existing `contracts/http/fixtures/v2/proofs.json`; no golden or protocol code was copied or changed. It compares both transcript hex values and verifies each golden Ed25519 signature with its fixture public key. It creates and reloads a key in a fresh disposable root, signs and verifies one Discord and one refresh transcript, and confirms the original signature fails after changing issuer, audience, operation, challenge ID, nonce, state, expiry text, embedded public key, or context. Other negatives reject a wrong decoded challenge length, padded/noncanonical base64url, invalid alphabet, and a field exceeding the u16 length bound.

## Verification

**Focused CTest: PASS (1/1) on two consecutive runs from the same unchanged build directory.** Both runs reported zero failed assertions, used distinct 128-bit random roots generated at test runtime, and removed each root after `Store` destruction. Target compile/link: **PASS**. No dependency was downloaded or installed.

Reproduction from the repository root, using the existing archives whose hashes match `client/provisioner/native-qa/dependency-lock.json`:

```powershell
cmake -S client/provisioner/native-qa -B out/httpv2-proof-qa/build -G Ninja `
  -DCMAKE_MAKE_PROGRAM="$env:MOTCHI_PINNED_NINJA" `
  -DCMAKE_BUILD_TYPE=Release `
  -DMOTCHI_SODIUM_ARCHIVE="$env:MOTCHI_SODIUM_ARCHIVE" `
  -DMOTCHI_NLOHMANN_ARCHIVE="$env:MOTCHI_NLOHMANN_ARCHIVE"
cmake --build out/httpv2-proof-qa/build --config Release --target native_http_v2_proof_qa_test --parallel 2
ctest --test-dir out/httpv2-proof-qa/build -R native_http_v2_proof_qa_test --verbose --output-on-failure
ctest --test-dir out/httpv2-proof-qa/build -R native_http_v2_proof_qa_test --verbose --output-on-failure
```

CTest passes only the existing build directory. At runtime the test generates 16 random bytes for the immediate child directory name, verifies that the path is absolute, normalized, under the build root, and within Store's 180-character bound, then requires the path to be absent and `create_directory` to succeed atomically before Store access. It refuses to open Store if freshness or path validation fails. After `store.reset()`, cleanup checks that the exact path is still a normal directory under the same build root and removes only that root; a scope guard retries cleanup if normal test flow exits early. The two verified runtime roots were `httpv2-proof-disposable-85e5565e92e0c8f73dfa8dd8b7cf7ace` and `httpv2-proof-disposable-f3d678756cb87aa3560bde22fbabe6c9`. Both logs report cleanup `removed`.

One root from the pre-review fixed-at-configure test, `out/httpv2-proof-qa/build/httpv2-proof-disposable-ba9343b4caf105ef57d80f95`, remains in the ignored build directory. Its exact resolved location and contents (only the prior run's lock file and DPAPI key in ordinary directories) were inspected. The automatic filesystem review rejected attempts to remove that older root. The current test does not touch it because it was not created by the current run. `git diff --check`: **PASS**.

**Local PE import/hardening check: PASS for this test executable.** The current `dumpbin` line reports `147` in its hexadecimal load-config format (`0x147`, decimal 327) Guard CF entries. It also reports x64, CET-compatible metadata, ASLR and DEP. Imports are `ADVAPI32.dll`, `CRYPT32.dll`, and `KERNEL32.dll`; no WinHTTP, WinINet, WinSock, or URLMon import is present. This is static image metadata/import evidence only, not runtime mitigation qualification.

| Evidence | SHA-256 |
| --- | --- |
| `out/httpv2-proof-qa/build/native_http_v2_proof_qa_test.exe` | `FE739ED8EA262D524984BBB51C18FAA8736D40DC38F2D33C6D60B39AC69FBBFF` |
| `out/httpv2-proof-qa/build.log` | `6A5EB8EF904504AD5729D19387CDE2302511DD74FD38D0D0CE983547C88AB2C0` |
| `out/httpv2-proof-qa/ctest-run-1.log` · result SHA | `64FD72BE4883F965FAE794614900D0EE26616A225B7513D759661ADB0765DBA6` |
| `out/httpv2-proof-qa/ctest-run-2.log` · result SHA | `E0FC42CD4BC6104B314FEC8AD532C8E5FBF9608A4F53D0FFAC141E8A8F6DBF43` |
| `out/httpv2-proof-qa/pe-hardening.log` | `9E02ECE76B1D2CAE002ED3F0A68994F203A75212F18FCDEFC487F388C0740073` |
| `out/httpv2-proof-qa/pe-imports.log` | `506503259076848CC926E56B03D46C58E0366DF0163FD596EFD0A80C9F5F3E0E` |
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
| `client/provisioner/native-qa/CMakeLists.txt` | `2BF99566DCA4E7787AD1E4E15A5BB4EFB19644A8E4F0A47A8D701EE7BA4CD5A5` |
| `client/provisioner/native-qa/http_v2_proof_qa.hpp` | `DC97114481A235CCAE8798EF77C318D56CFF0BEDDE73AA83E4FA06AB4B241950` |
| `client/provisioner/native-qa/http_v2_proof_qa.cpp` | `B1F25596173823505F90FEB2625BE3DF08D76F71719542AA47E0B773B4335230` |
| `client/provisioner/native-qa/http_v2_proof_qa_test.cpp` | `F955AFB6DCE42C75F56841DA8061163EACA4FF14CB5B5DED1C89996C167C2709` |

## Candidate integration evidence

At exact candidate `e76df1dcb6010f4b49dea2cb87b6409528c48477`, the isolated target rebuilt and CTest passed 1/1 with zero failed assertions and `disposable root cleanup=removed`. Candidate executable SHA-256: `8B3C5BCD405203C602998580D834DE2C37D6C9BFDD1BAB9FA2A19EB05686E974`; CTest `LastTest.log` SHA-256: `50DFDC56D25CF2FF22811D86793AA4026E7435D6C07CF42E698242B531AA38BB`. Candidate-only PE review: x64, CFG, CET-compatible static metadata, ASLR and DEP PASS; the Guard CF count is shown by dumpbin as hexadecimal `147` (327 decimal). Imports are only ADVAPI32/CRYPT32/KERNEL32, with no network DLLs. `pe-hardening.log` SHA-256 `4759A8B36826DDAE56929F74F97A875DF3B7F56C8FF7EC77489314196E959127`; `pe-imports.log` SHA-256 `D5350B27AB72FEAE330D994C53297C30F199709664D25C2EB54B74329584C2A5`. This is static image evidence only and does not qualify runtime CET.

## Limits and next step

This evidence is one local Windows host and a test-only signer/store composition. It does not establish HTTP behavior, provider parity or acceptance, enrollment, server acceptance, production authentication, native provider qualification, cutover, S06 acceptance, or runtime CFG/CET enforcement. Full native QA CTest was not run. Existing Go golden generation was not executed in this run; the checked-in shared golden transcript and signature vectors were consumed directly. The existing session gate and PLAN status remain unchanged.

Rollback: revert the package commits; remove ignored QA outputs only through a permitted cleanup path. Independent review of `90e520abba3baeae0cae938a56597c1de7b03fe7`: **REVIEWED_PASS**. The scoped changes are integrated into candidate `e76df1dcb6010f4b49dea2cb87b6409528c48477`; no push, main merge, provider cutover or release action occurred. One exact older disposable test root remains documented above and is not touched by the current test.
