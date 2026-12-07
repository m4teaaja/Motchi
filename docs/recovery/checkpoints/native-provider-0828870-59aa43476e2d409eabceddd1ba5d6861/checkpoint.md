# Local candidate checkpoint

- Date: 2026-12-07 (Europe/Berlin).
- Branch: `codex/integration-trial-s05-s08`.
- Candidate HEAD: `082887017104ea4f8710ce1485321914e603d5d4`.
- Local tracking ref base: `7c226d40ef7c32d90758da5aeab26a8534c6d8a5`; 35 commits ahead. No fetch/push performed, so this is not a live server comparison.
- Bundle: `codex-integration-trial-s05-s08.bundle` (3,174,068 bytes).
- Bundle SHA-256: `88339C4620E5910ADCB0AB04DDACDF8A204CC8423AEE94F1D7AFCF4E866C555A`.
- Bundle verification: complete history, no prerequisites.
- Restore verification: bare clone at `restore-check.git`, branch HEAD exactly `082887017104ea4f8710ce1485321914e603d5d4`; `git fsck --full` exit 0.
- Bundle scope: committed candidate history only. It does not contain untracked/ignored files, build outputs, external evidence, credentials, or QA key stores.
- Preserved dirty item: `tests/security/packaging/__pycache__/` in the candidate worktree; not included in the bundle.
- Existing protected old proof testroot in the separate `native-httpv2-proof` worktree remains untouched and was not copied.
- Usage at checkpoint: 49% remaining in the 5-hour window; 17% remaining in the weekly window. No credits available; ordinary usage allowed.
- Previous exact Candidate and source-package independent reviews: `0828870` REVIEWED_PASS, `90e520a` REVIEWED_PASS, `f84d551` REVIEWED_PASS. No running test/build processes observed.