# Independent S11 Go license notice review

**2026-12-03 · REVIEWED_PASS**

Reviewed exact remote candidate `db23270095fe8899a4bcf0b0f751010041942c8d` on `codex/s11-dependency-inventory`, relative to accepted inventory head `fb61291d4b8d51a94578ea87d3e8cb7b992fb871`. Scope is the offline Go license collector, notice manifest, copied texts, inventory references and focused tests. This review makes no legal interpretation and does not qualify Q12 or a release.

## Findings and scope

- The collector reads existing local module-cache ZIPs, recomputes each Go module archive `h1:` hash, and copies license/notice files only after a match against tracked go.sum. All 19 unique pinned module/version archives matched. No network, Go executable, download or dependency installation was used.
- The 21 copied files map to exact member paths in those verified archives, module names/versions in the manifest, and recorded destination SHA-256 values. One text expressly declares `Apache-2.0`; 20 have no explicit SPDX identifier and remain uninferred.
- The checked-in module lock/toolchain lock were not changed. The inventory JSON validates the notice-file hashes and retains the preliminary, non-SBOM status.

## Checks

- `py -3.15 -B -m unittest discover -s tests/security/packaging -p 'test_*.py' -v` — **PASS**, 8/8.
- Ran the collector twice against `C:\Users\mateaaja\go\pkg\mod`; both manifests matched the tracked manifest at SHA-256 `20ca208e2ab2ab6015586357f4fbbaeaf279fe40c7c403f3cf8eb27b48aa9fbb`.
- Regenerated the preliminary inventory twice; both matched the tracked JSON at SHA-256 `b51c2363ba09a7d04f81e9f8bc1820550dd1c17083617a782b54972a33780b7d`.
- `git diff --check fb61291d4b8d51a94578ea87d3e8cb7b992fb871 db23270095fe8899a4bcf0b0f751010041942c8d` — **PASS**. No module or toolchain lock change appears in the candidate diff.
- Hosted CI — **NOT_RUN**. Q12 and P7 — **NOT_RUN**.

Remaining gaps: pinned toolchain license texts are not inventoried and hosted runner images are not pinned. The inventory is not an SPDX/SBOM, package, legal conclusion, or Q12 acceptance.
