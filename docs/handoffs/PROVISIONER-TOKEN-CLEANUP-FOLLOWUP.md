# Provisioner token cleanup follow-up

| Identity | Value |
| --- | --- |
| Branch | `codex/provisioner-token-cleanup-followup` |
| Worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\provisioner-token-cleanup-followup` |
| Approved base / source candidate | `0e9092cac90eac6172b08e2bc4bb984ad04ffecb` |
| Implementation source SHA | `a691437ab000b593b6986cf9af6e3dda71f80545` |
| Handoff parent SHA | `a691437ab000b593b6986cf9af6e3dda71f80545` |

## Changes

- `dec64Bytes` rejects the wrong encoded length before allocating, uses strict raw URL base64 decoding, checks canonical re-encoding with a mutable byte buffer, and wipes any failed decode output. Regressions cover an overlong alphabet-only input, wrong length, nonzero unused trailing bits, and a valid round trip.
- Session refresh-token shape checking now inspects JSON bytes instead of unmarshalling into an immutable Go string. Strict duplicate-key scanning operates on a bounded mutable copy where `accessToken` and `refreshToken` string values are redacted before `json.Decoder.Token` sees them. The redaction detects escaped spellings of the token member names. Exact-key scanning wipes each temporary `json.RawMessage` value.
- `v2Session.UnmarshalJSON` defers a closure so it wipes the final `RawMessage` slices after unmarshal on success and error. `v2DiscordPoll` defers raw response cleanup on every post-read branch.
- V2 response caps now receive the expected success status set for each call. Only expected statuses get the success-body cap; every other status gets `maxErrorBytes` before reading. The Discord 202 pending flow and 204 revoke behavior retain their zero-body handling. A regression verifies a 200 response to an endpoint expecting 201 is bounded as an error.

The accepted initial HTTP V2 fixes remain intact: six delivery units with one composed `/v2/me`, current authorization for protected metadata and target requests, request-timeout and parent-cancellation classification, and confirmation-code collision cleanup. No contract, policy, entitlement, auth, retry, timeout, architecture, PLAN, runtime, service, CI, or release setting changed. No source was imported.

## Verification

Pinned Go `go1.27.4 windows/amd64` was used with executable SHA-256 `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`, `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`.

- **PASS** — `go test -count=1 ./client/provisioner`
- **PASS** — `go vet ./client/provisioner`
- **PASS** — `gofmt` on changed Go files
- **PASS** — `git diff --check` and staged-diff check
- **PASS** — Gitleaks 8.30.1 `protect --source . --staged --redact --no-banner`; no leaks found
- **PASS** — local author and committer identity `m4teaaja <346188538+m4teaaja@users.noreply.github.com>` verified; implementation commit author, committer and message inspected

These are scoped provisioner unit and static checks. Live service, full integration, branch CI, and independent review were not run.

## Limitations and handoff

Go cannot guarantee wiping transient runtime or compiler-created copies. This change avoids the identified immutable copies during response wire-shape validation and strict duplicate-key scanning, and wipes owned mutable buffers. The HTTP client still has to construct an Authorization header string to send a bearer; that outbound transport representation is outside the decoded wire-validation path addressed here. No claim is made that immutable strings or runtime internals can be erased.

Rollback the implementation with `git revert a691437ab000b593b6986cf9af6e3dda71f80545`; revert the handoff commit separately if needed. No push was made and PLAN progress was left untouched. Next action: independent review and applicable branch CI on the final branch HEAD.

## Wire-scan and RawMessage cleanup follow-up

| Identity | Value |
| --- | --- |
| Branch | `codex/provisioner-wire-scan-rework` |
| Worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\provisioner-wire-scan-rework` |
| Approved base | `76161d219ecb321da17a34408f02f2dc0cd4c434` |
| Implementation commit | `f949165eae56676ac0a92a78218671a209fb837c` |

Addressed the two residual review findings without changing HTTP V2 contracts or policy:

- Strict-scan redaction now recognizes `accessToken` and `refreshToken` with case-insensitive comparison after JSON escape decoding. Valid non-string scalar values under those names are replaced in the scan copy before `Decoder.Token` receives them. Tests cover case variants, escaped/case-variant names, and a digit-only numeric access token whose bytes are absent from the scan copy. The session decoder still rejects the numeric token type, and exact-key, duplicate-key, bounded-size, and nesting checks remain in place.
- `validSessionWireShape` now wipes each separately allocated entitlement `RawMessage`; `validMeWireShape` now wipes its top-level `RawMessage` map values and entitlement items on every return path.

All changes are independently authored in `client/provisioner`; no reference source or contract was copied or changed. No runtime guarantee of erasing immutable strings, compiler copies, or runtime internals is claimed.

## Verification

Pinned Go `go1.27.4 windows/amd64` executable SHA-256 matched the lock: `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`. Commands used `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`.

- **PASS** — `go fmt ./client/provisioner`
- **PASS** — `go test -count=1 ./client/provisioner`
- **PASS** — `go vet ./client/provisioner`
- **PASS** — `git diff --check` and staged-diff check
- **PASS** — owner author/committer identity verified; implementation commit identity and message inspected

These are scoped provisioner unit and static checks. Live service, full integration, branch CI, and independent review were not run. No push was made and PLAN progress was left untouched. Next action: independent review and applicable branch CI on this branch's final HEAD.

## Nested token redaction follow-up

| Identity | Value |
| --- | --- |
| Branch | `codex/provisioner-nested-token-redaction` |
| Worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\provisioner-nested-token-redaction` |
| Approved base | `00c6b9653f34d11ca4859da0c0389ff0fd08f681` |
| Implementation commit | `3a2d0e71cd7ee7a479d9438bef029dd45b9c3dcd` |

Closed the nested-value gap in `redactSessionTokensForStrictScan` without changing the HTTP V2 contract or policy. Every nested string value and numeric scalar under an access or refresh token value is neutralized in the mutable scan copy, including array elements. Nested object keys are replaced with a SHA-256 digest of their decoded JSON bytes using a mutable buffer, preserving equality for escaped and unescaped spellings so strict duplicate-key checks continue to work. Object/array delimiters and nesting remain intact. Typed decoding still rejects non-string token values. Tests assert nested secret bytes do not survive, expected malformed token structures still pass structural scanning, nested duplicate keys remain rejected (including escaped aliases), and typed session decoding rejects the wrong token type. Existing direct string, direct numeric, case-variant and escaped token-name coverage remains.

No source repository content was imported. No contract, policy, entitlement, auth, retry, timeout, architecture, PLAN, runtime, service, CI or release settings changed.

## Verification

Pinned Go `go1.27.4 windows/amd64` executable SHA-256 matched the lock: `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`. Commands used `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`.

- **PASS** — `go test -count=1 ./client/provisioner`
- **PASS** — `go vet ./client/provisioner`
- **PASS** — `gofmt` on changed Go files
- **PASS** — `git diff --check` and staged-diff check
- **PASS** — local author and committer identity verified; implementation commit author, committer and message inspected
- **NOT_RUN** — Gitleaks; staged files were limited to the scoped parser and test files and manually reviewed

These checks cover the provisioner unit package and static analysis only. Live service, full integration, branch CI and independent review were not run.

## Limitations and handoff

The scan copy replaces nested keys with SHA-256 digests to preserve duplicate-key equality without materializing key strings. As with any fixed-size digest, collisions are theoretically possible and could produce a false duplicate-key rejection. Go does not guarantee erasure of transient runtime/compiler copies; the implementation wipes owned mutable buffers but makes no claim that immutable strings or runtime internals can be erased. No push was made and PLAN progress was left untouched for the plan steward. Roll back with `git revert 3a2d0e71cd7ee7a479d9438bef029dd45b9c3dcd`. Next action: independent review and applicable branch CI on the final branch HEAD.

## Malformed JSON scan bounds follow-up

| Identity | Value |
| --- | --- |
| Branch | `codex/provisioner-json-scan-bounds` |
| Worktree | `C:\Users\mateaaja\Documents\Motchi-worktrees\provisioner-json-scan-bounds` |
| Approved base | `48ac2ed42c454bc56697dc68c530121921327b0e` |
| Implementation commit | `aadf44bcd8affc3a99a66bb2eac8cd361275bd72` |

The strict scanner now applies `json.Valid` to the bounded original bytes before redaction or any `json.Decoder.Token` call. Invalid JSON is rejected before tokenization, and the redactor returns a byte-for-byte copy for invalid input. `digestJSONKey` checks quote bounds, trailing escapes, and short `\u` escapes before slicing, so malformed direct inputs do not panic. Valid token redaction, duplicate-key comparison, size limits and nesting checks are unchanged.

The deterministic regression uses a nested token object with a truncated Unicode escape and an original secret value. It verifies invalid input remains unchanged by redaction, strict scanning rejects it, and an instrumented tokenizer is not called. Additional malformed digest inputs cover short keys and truncated escape lengths. No contract or policy change was made; no source repository content was imported.

## Verification

Pinned Go `go1.27.4 windows/amd64` executable SHA-256 matched the lock: `8328d44e29aafb5779e4424c639fa18cbd0a437cf71faa0b0f1ccc7b2c6fb98c`. Commands used `GOTOOLCHAIN=local`, `GOFLAGS=-mod=readonly`, and `GOWORK=off`.

- **PASS** — `go fmt ./client/provisioner`
- **PASS** — `go test -count=1 ./client/provisioner`
- **PASS** — `go vet ./client/provisioner`
- **PASS** — `git diff --check`
- **PASS** — owner author and committer identity verified; implementation commit identity and message inspected
- **NOT_RUN** — live service, full integration, branch CI, independent review, and Gitleaks

These are scoped provisioner unit and static checks. No push was made and PLAN progress was left untouched for the plan steward. Roll back the implementation with `git revert aadf44bcd8affc3a99a66bb2eac8cd361275bd72`; revert the handoff commit separately if needed. Next action: independent review and applicable branch CI on the final branch HEAD.
