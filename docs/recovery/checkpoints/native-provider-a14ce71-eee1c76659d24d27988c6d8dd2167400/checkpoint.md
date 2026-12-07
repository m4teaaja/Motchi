# Local candidate checkpoint

- Date: 2026-12-07 (Europe/Berlin).
- Branch: `codex/integration-trial-s05-s08`; exact HEAD: `a14ce71408755bd7f6afea56ef22f52109d0e9e9`.
- Local tracking ref: `7c226d40ef7c32d90758da5aeab26a8534c6d8a5`; ahead count: 41 (no fetch performed).
- Bundle: `codex-integration-trial-s05-s08.bundle`; bytes: 3177457; SHA-256: `7E7E30BDCFAB8936CE0B571F7C281945C7279A58A8428E89FEBDB3B6A1A85BD7`.
- Restore: bare clone branch SHA matched; `git bundle verify` reported complete history/no prerequisites; `git fsck --full` passed.
- Bundle includes committed candidate branch history only. It excludes untracked/ignored files, build outputs, external evidence, credentials, QA keys/stores, and other worktrees.
- Prior checkpoints at `082887017104ea4f8710ce1485321914e603d5d4` and `981f35cd97e0c9919d8928792b22275d1343c201` remain preserved.
- Preserved dirty item `tests/security/packaging/__pycache__/` remains untouched and excluded.
- No remote push, hosted CI run, main merge, provider cutover, or release action occurred.

## Sprint ledger · 2026-12-07

| Package | Start SHA | Result SHA | Tests / review | Integration |
| --- | --- | --- | --- | --- |
| Trust-State V1 `store::Load` fixture composition | `082887017104ea4f8710ce1485321914e603d5d4` | `981f35cd97e0c9919d8928792b22275d1343c201` | CTest 1/1; 21 new fixture loads + 10 restart rows PASS; symlink fixture BLOCKED by host policy; independent REVIEWED_PASS | Fast-forward into candidate; evidence captured at exact source SHA |
| Pipe V2 helper/lifecycle composition | `082887017104ea4f8710ce1485321914e603d5d4` | `e51f75d82e14bc5927be9a3789f2411d1cfcdd4d` | CTest 6/6; lifecycle self-test exit 0; 28 helper-only assertions PASS; first review REWORK corrected; final independent REVIEWED_PASS | Merge `7b81d715967b07348442a254301aae6ea27e3f65`; exact candidate build and focused tests PASS |
| Evidence and parity handoffs | `7b81d715967b07348442a254301aae6ea27e3f65` | `a14ce71408755bd7f6afea56ef22f52109d0e9e9` | `git diff --check` PASS | Updated `NATIVE_PROVIDER_PARITY.md` and two scoped handoffs |

- Current candidate: `a14ce71408755bd7f6afea56ef22f52109d0e9e9`, branch `codex/integration-trial-s05-s08`.
- Local tracking ref remains `7c226d40ef7c32d90758da5aeab26a8534c6d8a5`; candidate is 41 commits ahead of that local ref. No fetch was performed, so no live-server comparison is claimed.
- Latest bundle at the top of this file covers the full current committed branch, restores to the exact candidate SHA, and passed bundle verification and `git fsck --full`.
- Latest exact-candidate evidence: Pipe test executable SHA-256 `ca2930f7fc9c9e78b257dded5c5236c19f6c8c20b4d3040718c51eaec38e185f`; focused CTest log `1775cd6af1319b8034d0a0022b69208fcf3deb71f3999a72d88b0813260d244d`; fixture log `ba53efdf846e2dda578319c09298a6e4e7b496bf4983e8555c3e7662f06985f7`. Trust-State transaction CTest evidence is bound to source `981f35cd`; no trust transaction source changed afterward.
- Trust-State composition remains read-only. ADR-005 provider/consumer/independent acceptance is pending; Go schema 3 and V1 schema 1 remain separate. No writer bridge, durability, power-loss, production placement, or cutover qualification.
- MOT-004 reference measurements already exist for a prior source/profile with 24 workloads × 20 paired runs, zero decision mismatches, and independent review. They are reference-only and not current-candidate or minimum-host evidence; unchanged measurements were not repeated.
- The dirty S09 worktree at `687523db61dabaa8e5a80507757f82497237517c` remains untouched and unintegrated. Read-only review found raw custom-size, date-range, scalar-depth, wrong-length signed hash, empty-payload error-phase, duplicated state logic, and consumer-path ownership issues. It requires correction and fresh review before integration.
- Hosted CI remains BLOCKED by billing; no new CI attempt, push, main merge, release, or provider cutover occurred. Native runtime CET remains BLOCKED; shipping Go CFG/CET remains FAIL. OD-01 and H2 were not reopened.
- Current usage reading: 70% consumed in the 5-hour window and 86% consumed weekly (30% and 14% remaining); ordinary usage allowed, no credits. GPT-only work used GPT-6 Luna High and GPT-6.2 Sol High; no Astra or Claude. No active agents/processes remain.
- Preserved dirty item `tests/security/packaging/__pycache__/` remains untouched and excluded from all bundles.
- Next action: obtain the recorded S00 provider/consumer/independent acceptance before any V1 writer/bridge work; use a host with authorized reparse/CET capabilities only when that qualification is scheduled. Resume from this candidate and checkpoint.
