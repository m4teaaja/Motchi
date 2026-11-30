## Purpose

<!-- What and why. Link the work package (e.g. FND-01) and session (e.g. S00). -->

- Work package / session:
- Base SHA and branch:

## Scope and ownership

- [ ] Changes stay inside the session's allowed paths ([session index](../docs/sessions/SESSION_INDEX.md)).
- [ ] No shared contract (`contracts/`) changed, or the change has steward + consumer review, updated golden fixtures and an ADR amendment.
- [ ] No blocked gate advanced (canonical Stage 0/G2, G4, game host, production distribution).

## Source provenance

<!-- Reference A (MIT) copies: product path, A path, SHA-256, notice file. Reference B (OD-06): for any reused first-party material record product path, B path, SHA-256 and applicable licenses/notices. Preserve third-party terms for both references. -->

## Tests and evidence

| Command | Environment | Result (PASS/FAIL/BLOCKED/NOT_RUN) | Evidence |
| --- | --- | --- | --- |
| | | | |

- [ ] `ci-gate` is green on the exact head SHA under review.

## Security and lifecycle impact

<!-- Trust, credentials, network, capture/input, thread ownership, quiescence, unload, persistence. -->

- [ ] No secrets, keys, tokens, absolute workstation paths, binaries or reference checkouts in the diff.
- [ ] Commit author/committer is the approved owner identity; no AI co-author trailers or attribution.

## Open issues and rollback

<!-- Known defects, follow-ups, and how to revert safely. -->

## Review

Approval covers one tested SHA. The maintainer compares the approved SHA and its checks immediately before merging. While branch protection is unavailable, the maintainer applies this checklist manually (see docs/development/GIT_WORKFLOW.md).