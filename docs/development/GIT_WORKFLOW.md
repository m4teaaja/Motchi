# Git workflow

[Private Motchi on GitHub](https://github.com/m4teaaja/Motchi) is the authoritative repository. Fetch from `origin` and use `integration/autonomous-dev` as the campaign integration branch. `main` is the final merge destination. Read [repository setup](GITHUB_SETUP.md) for effective server controls. The maintainer enforces the review and CI rules while GitHub branch protections are unavailable. The P00 initial publication is the bootstrap exception for establishing `main`.

## Start work

1. Read [AGENTS](../../AGENTS.md) and the assigned [session prompt](../sessions/SESSION_INDEX.md). Identify work packages, allowed files, contract versions and prerequisites.
2. Check `git status --short --branch`, `git worktree list`, `git remote -v` and existing branches. Fetch `origin` and record the approved start SHA. Resolve an unexpected remote, revision or dirty tree with its owner before switching or editing.
3. Create or resume the assigned short-lived branch in its own worktree from the authorized revision. Keep each branch/worktree under one writer. Coordinate shared interfaces through the steward and do not touch another agent's staged files or worktree.
4. Make focused changes and run applicable tests. Review staged paths, diffs, binary/fixture exclusions and sensitive material. Commit atomic checkpoints with clear messages. Keep unrelated changes in their existing locations.
5. Update the session handoff and the assigned progress row in [PLAN](../../PLAN.md). The plan steward serializes progress edits and review of blocked gates. If multiple agents are active, include the proposed progress change in the handoff or PR until the steward applies it. Preserve the rest of the plan.
6. Verify the complete outgoing range and push the assigned branch to the private repository via the owner's authorized authentication. Prepare a PR or documented integration handoff naming its review owner. CI and a reviewer independent of the change must approve the head SHA before an authorized maintainer merges. Review and recheck after any update.
7. Delete merged feature branches/worktrees only with authorization and after verifying evidence and local changes. Owner decision C supplies authorization for final campaign branch cleanup after verified healthy `main` and evidence preservation. Never force-push, delete `main`, rewrite existing history without explicit owner approval, bypass review, merge another agent's protected change, or authorize a production release.

| Purpose | Branch convention |
| --- | --- |
| Feature | `feature/<work-package>-<description>` |
| Bug fix | `fix/<work-package>-<description>` |
| Refactor | `refactor/<description>` |
| Release preparation | `release/<version>` |
| Hotfix | `hotfix/<description>` |
| Documentation | `docs/<description>` |

Use short lowercase hyphenated descriptions and the work-package identifier when required. Branches are temporary revision-management tools. Channel promotion is a signed release operation reviewed under the [release workflow](RELEASE_WORKFLOW.md).

## Final campaign merge and cleanup

Under owner decisions A and C, complete PLAN and pass all applicable acceptance criteria before starting final merge. Conduct independent final integration review, run the full relevant suite on the reviewed SHA, and complete documentation and evidence. An authorized maintainer merges `integration/autonomous-dev` into `main` without further owner approval, through the reviewed workflow and required CI. Verify the resulting `main` SHA and healthy checks on `main` before cleanup. The merge conveys no Beta or Stable publication authority.

Preserve relevant research, results and evidence in the repository and verify no necessary unmerged work is lost. Then delete remaining obsolete local and remote project development and test branches, including `integration/autonomous-dev` and `fix/S00-ci-gate-negative-probe`. Finish with `main` as the only project branch. [Owner decisions](../OWNER_DECISIONS.md)

## Owner identity and attribution

Use the owner-approved `m4teaaja` author and committer name and the owner's verified GitHub email or GitHub-provided noreply address. The initial workspace uses `346188538+m4teaaja@users.noreply.github.com`. Set and verify identity with repository-local Git config, including from linked worktrees. Leave unrelated global Git settings alone. Use the owner's authorized GitHub authentication, with credentials in an approved local credential manager. Never paste credentials into a chat, terminal command line, a PR, or the repository.

Before each push, verify `git config --local --get user.name`, `git config --local --get user.email`, `git var GIT_AUTHOR_IDENT` and `git var GIT_COMMITTER_IDENT`. Inspect every outgoing commit's recorded author, committer and message with `git log --format=fuller <approved-base>..HEAD`, or inspect all outgoing history for the initial publication. Confirm that inherited hooks, templates and environment overrides have introduced no conflicting identity or attribution. If a previously committed author differs from the approved identity, halt publication and request a non-destructive owner reviewed resolution. Never rewrite existing history without explicit owner approval.

Do not use ChatGPT, Codex, Claude, Anthropic or OpenAI as authors or co-authors. Keep automatically generated AI co-author trailers and attribution footers out of commit messages and PR descriptions. Disable automatic attribution in coding-agent settings wherever supported and allowed. If a client cannot honor the owner-approved identity/message policy, stop that publication path. Preserve all legally required copyright notices, third-party credit and license information. [GitHub commit email guidance](https://docs.github.com/en/account-and-profile/how-tos/email-preferences/setting-your-commit-email-address)

## Review and CI

PRs state purpose, work package, scope, source provenance, exact commands and evidence, security/lifecycle impact, open issues and rollback. Approval covers one tested SHA. The maintainer compares that SHA and checked statuses immediately before merging. Restrict write access to authorized contributors and use the repository audit trail and ref checks to detect direct pushes, forced updates or branch loss. On a protection gap, stop and have the maintainer reconcile through reviewed commits.

S00 implements GitHub Actions for PR and main changes. It must use full commit pins for external Actions, minimal explicit permissions, no secrets for PR jobs, no privileged execution of untrusted PR code and no persisted checkout credentials. Start with a named aggregate gate and surface contract/build checks plus a pinned secret scanner on the outgoing range and relevant history. Scan errors fail the scope. Add dependency monitoring for the checked-in Go modules, pinned native/build dependencies and workflows as manifests appear. Publish sanitized test evidence tied to commit and artifact identity. CI must never assign itself approval or release authorization.

Keep credentials, sensitive evidence, game assets, runtime binaries, resource dumps, external reference checkouts and machine-local paths outside tracked files. Resolve A and B with local environment variables `MOTCHI_REFERENCE_A` and `MOTCHI_REFERENCE_B` or an ignored machine-local configuration. Validate these roots before reading. Always keep them outside the product worktree. Review the staged file set and range before any upload even with automated scanning.
