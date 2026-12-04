# Provisioner HTTP V1/V2 review fixes

**Branch:** `codex/provisioner-http-v2-fixes`

**Worktree:** `C:\Users\mateaaja\Documents\Motchi-worktrees\provisioner-http-v2-fixes`

**Base:** `6d79a1d47d811c6cd8698541f0d626070a3e78ec`
**Implementation commit:** `d4afc42884f9a031db46a5b1141df5abb267c677`

## Changes

- Composed V2 authentication now passes its validated current grants into the next target-selection check once, keyed by an in-memory SHA-256 digest of the bearer. This removes the redundant `/v2/me` while preserving local grant selection and the metadata and target GET authorization path. V1 entitlement behavior is unchanged.
- V2 error responses are bounded to 1,024 bytes in `rawV2`, including unknown-length bodies. `HTTPClient.exchange` now checks its request context after a successful consume as well as after a failed consume. It still classifies parent cancellation and request timeout through the existing typed failure mapping.
- Browser confirmation-code replacement wipes the collided buffer immediately, and deferred cleanup now wipes the final replacement buffer. Session bearer fields decode into mutable byte slices; validation, replacement, acceptance and response-error paths wipe the mutable token buffers and bounded raw response data.
- Added direct regressions for a composed coordinator V2 startup (one `/v2/me`, six total delivery units), 1,025-byte known/unknown-length error bodies, success returned after the request deadline, parent cancellation after consume, confirmation collision replacement and invalid-session wiping. Updated the refresh fixture for mutable session fields.

All changes are independently authored within `client/provisioner`; no reference repository files, contracts, policy, PLAN, runtime, release configuration or production environment were changed. No source was imported.

## Verification

Pinned Go `go1.27.4 windows/amd64` was used from the existing local tool cache. Its executable SHA-256 matched the lock: `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`.

With `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`:

- **PASS** — `go fmt ./client/provisioner`
- **PASS** — `go test -count=1 ./client/provisioner`
- **PASS** — `go vet ./client/provisioner`
- **PASS** — `git diff --check` and staged-diff check
- **PASS** — Gitleaks 8.30.1 `protect --source . --staged --redact --no-banner`; no leaks found
- **PASS** — repository-local author and committer identity verified as `m4teaaja <346188538+m4teaaja@users.noreply.github.com>`

The composed delivery test uses owned synthetic HTTP responses and a test verifier; it establishes the client request count and local selection behavior, not a live-service or full S09 acceptance result. Full integration, CI and independent review were not run here.

## Findings and handoff

All four assigned findings are addressed. No contract or policy change was required. Roll back with `git revert d4afc42884f9a031db46a5b1141df5abb267c677` if review rejects the implementation. Next action: independently review the exact implementation SHA and run the applicable branch CI. Work was not pushed; PLAN was left untouched as explicitly scoped.
