# GitHub setup record

P00 initialized the product workspace as a Git repository with `main` and configured `origin` as `https://github.com/m4teaaja/Motchi.git`. Git and Git Credential Manager were available. GitHub CLI was absent. Git Credential Manager authenticated the owner's `m4teaaja` account via browser sign-in. Repository-local author and committer identity use the owner's GitHub noreply address. Global Git settings were kept intact.

| Checked item | Verified state |
| --- | --- |
| Repository and access | [m4teaaja/Motchi](https://github.com/m4teaaja/Motchi) returned private visibility, owner admin/push access and default branch `main`. No remote refs or branches existed before initial publication. |
| Branch protection and rulesets | Both endpoints denied access due to the private repository's current plan. GitHub does not enforce reviews, CI, force-push prevention or deletion prevention for `main` under these controls. The maintainer applies the documented workflow and keeps write access limited. |
| GitHub Actions | Enabled, full action commit-SHA pinning required. Default workflow token is read-only. Actions cannot approve pull requests. Workflow implementation is assigned to S00. |
| Secret scanning | GitHub's repository endpoint reports disabled. Personal private repository eligibility is limited by GitHub's feature availability. Require staged and history review, then add pinned local/CI scanning in S00. |
| Dependency monitoring | Dependabot vulnerability alerts enabled and verified. S00 configures supported dependency manifests and inventory/check coverage as dependencies enter the repository. |
| Initial publication | Use the Git history and `origin/main` for the actual commit SHA. A commit cannot include its own SHA. Validate the upstream relationship and use the remote branch head, rather than a documentation field, as evidence of publication. |

No paid plan or feature was enabled. The [Git workflow](GIT_WORKFLOW.md) defines the PR, review, recoverability and release-approval rules. Recheck available protection if the plan changes. Once CI reports the agreed check names, configure review, required checks, no force-push and no deletion wherever supported. GitHub Actions setup and secret/dependency CI gates remain S00 work. [GitHub branch protection availability](https://docs.github.com/en/repositories/configuring-branches-and-merges-in-your-repository/managing-protected-branches/about-protected-branches) · [GitHub secret scanning availability](https://docs.github.com/en/code-security/how-tos/secure-your-secrets/detect-secret-leaks/enable-secret-scanning)
