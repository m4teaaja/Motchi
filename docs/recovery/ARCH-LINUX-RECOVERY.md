# Motchi disaster recovery after Windows disk loss

This private repository is the authoritative source. Do not merge this recovery branch into `main` as part of the backup operation.

## Restore the primary source

1. On a clean machine, clone `https://github.com/m4teaaja/Motchi.git` using authorized GitHub access.
2. Fetch all branches and tags: `git fetch --all --tags --prune`.
3. Verify `codex/integration-trial-s05-s08` is `a14ce71408755bd7f6afea56ef22f52109d0e9e9` and `codex/s09-native-composed-parity` is `75d97bcbd5e53faf2bdefb0e031fd1d962fe5b57` (backup checkpoint 2026-12-07).
4. Check out either branch explicitly; do not merge to `main` unless separately authorized.
5. The latest contract resolution handoff and this guide are on `backup/emergency/recovery-docs-a14ce71`; inspect the exact remote SHA recorded by `git ls-remote` and check out that backup branch to recover both files.

## Recover all local refs and WIP snapshots

The emergency ref-preservation branch `backup/emergency/all-local-refs-20261207` contains a manifest mapping original local branch names to exact commit IDs, with those commits reachable as parents. It also contains parent commits for dirty-worktree source snapshots when they passed the content review. Read `docs/recovery/LOCAL-REF-MANIFEST.txt` from that branch, then recreate an original ref with `git branch <name> <full-sha>` as needed. Do not overwrite an existing remote ref.

The manifest marks worktrees whose dirty state could not be uploaded, ignored/generated items excluded from snapshots, and non-Git evidence that needs owner retrieval. This commit is a preservation container, not a merge candidate.

## Non-Git recovery data

This repository does not contain ignored credentials, private keys, local `.env`, machine configuration, QA databases, or arbitrary build output. Never upload them to GitHub. Obtain credentials again through their authorized providers. Refer to the separately recorded local evidence locations in the manifest and preserve the protected HTTP-V2 testroot via its existing approved backup mechanism.

## Verify after restore

Run `git fsck --full`, compare each expected full SHA above, inspect `git status --short --branch`, and confirm the handoff files and manifest exist. A remote clone verifies Git objects only; it does not restore untracked evidence or ignored local state.
