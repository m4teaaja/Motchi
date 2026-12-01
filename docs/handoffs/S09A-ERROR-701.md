# S09a Error 701 local QA candidate handoff

**Status:** local integration candidate ready for independent review. This is not S08/S09 acceptance, activation, or a release candidate. The S00 contract freeze/provider-consumer review and root independent review remain pending. No remote push or production operation was performed.

## Candidate and source provenance

- Candidate worktree: `s09a-701-error701`, branch `codex/s09a-701-error701`.
- Integration baseline: `a61e2831c930b5064d5e77defaa0352e1195d281`.
- Intermediate S05 checkpoint: `16423b3d70694fc7ffa91871eef5656f78098385`.
- S00 contract source: worktree `s09a-701-contract`, baseline `a61e2831c930b5064d5e77defaa0352e1195d281`. The contract spec, schema, reference validator, golden corpus paths and each file's SHA-256 were compared with the candidate; all matched byte-for-byte. The source worktree's ADR/handoff and uncommitted contract work were not modified.
- S06 provisioner snapshot: worktree `feature-PRV-01-02-provision`, source HEAD `8688eea7ba1b2e1bdd27140345478eb728d492a3`; its existing dirty `client/provisioner/http_v1.go`, untracked test, and handoff remain untouched. Candidate copied the current source snapshot as a proposed integration input.
- S07 service snapshot: worktree `feature-SVC-01-03-service`, source HEAD `2f4934099665933298895976b685b110ab8bf29c`; its pre-existing dirty changes remain untouched. Candidate copied the current service snapshot as a proposed integration input.
- S09a fixture source: S06 `out/codex-review-s09a`; the one-byte cancellation probe was adapted from `feature-INT-09a-slice/out/s09-acceptance-check/partial-body/partial_body_test.go`. These are QA inputs, not shipping code.
- All signing in tests uses disposable in-memory Ed25519 keys and synthetic TUF metadata. No reference repository, game artifact, production key, or production environment was used.

## Changes in this candidate

- S05 adds strict custom assignment-target validation from the approved S00 corpus, authenticated applicability verification under enrolled-root TUF channel delegation, and a distinct applicability rollback floor. It keeps V1 verification behavior separate. Applicability expiry is persisted as a canonical whole-second UTC string so the signed schema's upper dates do not overflow `UnixNano`.
- The verifier checks the signed assignment descriptor and rollback floor before requesting runtime bytes. Missing/malformed descriptor or a bad binding maps to 701; an expired signed applicability maps to 702; a rollback maps to 703; a genuinely absent compatible runtime maps to 704. Applicable acceptance is rechecked after exact payload verification and before publication/claim. Same-ordinal role/target/assignment identity cannot be rebound; an increase in promotion ordinal requires a higher channel-role version. The V1 state remains distinct from the V2 floor.
- Provisioner verification carries the applicability requirement through the request path and uses the V2 preflight/accept path only for that mode. The S09a pair selector requires the runtime plus `.assignment.json` companion.
- The S07 inventory verifier correlates the signed descriptor with the exact assignment bytes and evidence digest, includes applicability in its release floor, and retains the existing manual promotion approval path. The external S07 activation tests now use descriptors; the stable promotion fixture supplies owner approval. No promotion or publication was run.
- The S09a harness has no obsolete 704 skip fallbacks. It asserts the expected entitlement mode and byte/request behavior, including a one-byte stalled download cancellation probe.
- The disposable S09a publisher authors signed companion metadata for its QA fixtures. There is still no deployable release signer or production channel-promotion authoring workflow in `release/`; this candidate does not supply or claim one.

## Verification evidence

Pinned Windows amd64 Go 1.27.4 was used with `GOTOOLCHAIN=local`, `GOPROXY=off`, `GOSUMDB=off`, `GOWORK=off`, `GOFLAGS=-mod=readonly`, the S05 prepared module cache, and ignored candidate-local `GOCACHE`/temporary outputs.

| Scope | Command | Result |
| --- | --- | --- |
| S05 policy, TUF, applicable release trust regressions, S00 reference corpus, and provisioner | `go test -count=1 -timeout=90s ./release/policy ./release/policy/tuf ./tests/security/release ./tests/security/release/tuf ./tests/contract/artifact ./client/provisioner` | **PASS** |
| Existing S07 inventory activation and manual promotion regressions, against this candidate | From `tests/integration/service`: `go test -count=1 -timeout=120s ./...` | **PASS** |
| Complete S09a slice matrix | From `tests/integration/slice`: `go test -json -count=1 -timeout=180s ./...` | **PASS**, 4 top-level tests, 0 failures, 0 skips. Allowed startup; zero-byte denial; cancellation mid-download; second startup downloads fresh. |

Top-level JSON evidence is saved in ignored local output at `out/s09a-error701/s09a-final.json`. It is a local QA artifact and is not included in the outgoing source change. Formal S09a acceptance remains **NOT_RUN** pending independent review. Applicable fixture-level verification is **PASS**; production Q10/Q11 claims remain **BLOCKED**.

## Authority, limitations, and remaining gates

- Stable and Beta owner approval remains required under the documented channel workflow. The S07 manual approval enforcement is retained and exercised. Dev eligibility is not activated here.
- The S00 contract still requires steward freeze and provider/consumer review. S05/S11 and cross-owner S06/S07 review remain outstanding. Root independent review of the exact candidate must happen before any S08/S09 acceptance or activation.
- No production signer, durable channel authoring/promotion workflow, production keys, production trust root, release publication, or deployable signer implementation is established by this candidate.
- No canonical game/startup, distribution, or Q10/Q11 product acceptance is claimed. Stage 0/G2, canonical G4, reference G3/G4, and production distribution retain their existing blocked/no-go status.
- `PLAN.md` phase progress was not advanced: its relevant work remains **NOT_RUN** for acceptance until the required reviews and gates pass.

## Rollback and next action

This work is isolated on a local branch and has not been pushed or merged. To roll back candidate integration, reset/delete only `codex/s09a-701-error701`/its isolated worktree; preserve the S05 checkpoint if retaining the verifier work for review. The original S00/S06/S07 worktrees and integration/main worktree were not edited.

**Next action:** root independently reviews the exact local candidate SHA and evidence, then the contract steward and owning S06/S07 reviewers decide whether to prepare accepted integration changes. Do not treat this handoff as permission to publish, activate, merge protected work, or advance S08/S09.