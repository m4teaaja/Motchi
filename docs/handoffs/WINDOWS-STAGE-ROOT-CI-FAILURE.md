# Windows staging root CI failure

## Identity

| Field | Value |
| --- | --- |
| Worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\windows-stage-root-ci-failure` |
| Branch | `codex/windows-stage-root-ci-failure` |
| Approved base | `2257a17c7758b738e54396c1e1414c6437378404` |
| Reported failing run | GitHub Actions run 83, commit `7a8102f13fbcb08a68c0d0e4fa27abc818773b30` |
| Implementation commit | `f1d55c433525bde248b2c45ee87278ecfc0be039` |
| Test source SHA | `f1d55c433525bde248b2c45ee87278ecfc0be039` |
| Toolchain | Locked Go 1.27.4, `windows/amd64`, executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c` |

## Change

Run 83 stopped after `/v2/me` and four metadata delivery units, before the target request. The composed test uses `t.TempDir()` as its staging root. Windows staging pinned every ancestor and required `GetFinalPathNameByHandle` to equal the lexical path. A hosted temp path represented through a drive alias can resolve to the same directory under a different canonical name, so pinning rejected it with `staging directory resolved unexpectedly` and surfaced code 803.

Reproduced the path condition locally with a temporary `SUBST` drive: the existing strict pin rejected `X:\stage-root` at ancestor 1, while that directory resolved to the same NTFS directory under its canonical path. This reproduces the suspected Windows alias failure mode; it does not prove that run 83 used that exact alias.

`createStage` now asks the platform root boundary to resolve and pin its root. On Windows, the implementation holds no-delete-sharing handles for every original ancestor, rejects reparse points, obtains the root's final local drive path and file identity, pins the canonical ancestor chain, and confirms the canonical root is the same file. It checks fixed NTFS for both paths and uses the canonical path for directory creation, file I/O and cleanup while retaining the guards. The Linux implementation returns the already-pinned cleaned path.

Added a Windows regression that confirms the pre-existing lexical pin rejects a `SUBST` alias, the resolved pin returns the same file identity, staged files use the canonical path, and the staged path remains usable after removing the alias. The composed test now includes its staging-root path in failure output to distinguish a runner-specific path issue.

Source and test are independently authored from the current Motchi implementation and observed failure behavior. No reference repository code was copied. No CI workflow, contract, policy, S09 file or PLAN status was changed.

## Verification

All commands ran in the worktree on Windows with the pinned Go 1.27.4 executable and `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, `GOWORK=off`, `GOENV=off`.

| Command | Result |
| --- | --- |
| `go fmt ./client/provisioner` | PASS |
| `go test -count=40 -run '^(TestComposedV2ProvisionUsesSixDeliveryUnits\|TestWindowsStageRootResolvesDriveAliasBeforeStaging)$' -v ./client/provisioner` | PASS, both tests passed in all 40 repetitions |
| `go vet ./...` | PASS |
| `go test -count=1 ./...` | PASS, every root Go module package |
| `git diff --check` | PASS |

These are local Windows results for the tested source tree. The exact hosted run-83 environment has not been rerun. The diagnostic now prints the temp root and wrapped staging error if a similar hosted failure occurs.

## Disposition and next action

The alias root failure is fixed while preserving fixed-NTFS, ACL, file identity, no-reparse, ancestor pin and fail-closed checks. CI run 83 remains historical evidence and is not changed by this local result. Run the assigned branch through hosted Windows `go-test`, then confirm the regression and composed test pass on that exact CI SHA. Do not change the CI temp policy unless that run shows a different root cause.

Rollback: revert the implementation commit, then revert this handoff commit. No push or merge was performed. No product gate or acceptance status was advanced.
