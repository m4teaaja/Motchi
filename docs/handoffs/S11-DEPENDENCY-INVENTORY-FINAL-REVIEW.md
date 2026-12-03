# Independent S11 dependency inventory final review

**2026-12-03 · REVIEWED_PASS**

Reviewed exact remote candidate `fb61291d4b8d51a94578ea87d3e8cb7b992fb871` on `codex/s11-dependency-inventory`, including the corrections to the prior findings recorded in review commit `7e942c7b3108af2e4bc027cdaf30647b727e1d26` and summarized in [the S11 handoff](S11.md). The scope is the offline preliminary dependency inventory and its focused tests; it does not qualify a package or release.

## Findings and scope

- Both tracked native TUF CMake files record the nlohmann/json 3.12.0 `URL_HASH` as `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`; both paths and hashes appear in generated inventory JSON.
- The tracked native TUF README supports the libsodium 1.0.22 source archive (`adbdd8f16149e81ac6078a03aca6fc03b592b89ef7b5ed83841c086191be3349`), static library (`44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9`), and ISC license text (`508a76d186356c0dd807a670ef510964f8724557024796a2c426c6c0e19ab683`) evidence.
- Inventory reports both full-commit GitHub Action pins found in the tracked workflow and hashes that source file. go.sum validation requires an h1 checksum with valid base64 SHA-256 payload. Local replacements are resolved relative to their module; in-repository targets must exist and contain `go.mod`, otherwise provenance and license are marked BLOCKED/UNKNOWN. All current local replacements resolve to tracked Motchi module directories.
- Generator reads local files only; no network or third-party dependency/license evidence was invented. The output remains preliminary and is not an SPDX/SBOM, package, CI gate, or Q12 acceptance claim.

## Checks

- `py -3.15 -B -m unittest discover -s tests/security/packaging -p 'test_*.py' -v` — **PASS**, 5/5.
- Generated inventory twice to separate ignored output paths; both matched the tracked JSON at SHA-256 `9d584c3bce88090e6cc00d2d0f79e370b0a161ec05f1b9b2afc812582c28873a`.
- `git diff --check 3cd8d717a6682aa86bb5d9abd855ff263ec046b2 fb61291d4b8d51a94578ea87d3e8cb7b992fb871` — **PASS**.
- Hosted CI — **NOT_RUN**. Q12 and P7 — **NOT_RUN**.

Remaining inventory gaps are third-party Go/tool license texts and unpinned hosted runner images. These do not prevent acceptance of this scoped inventory correction.

