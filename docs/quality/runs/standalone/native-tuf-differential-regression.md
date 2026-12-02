# S09 · Native TUF differential regression corpus

**Run date:** 2026-12-02
**Baseline:** `d4c8a748b275d0f559522c23bd29d732b8224328` (`codex/s09-native-tuf-extend`)
**Implementation under comparison:** `1c3bbdb54b153e91517a57067fa4d5c978580021`
**Scope:** test-only synthetic differential evidence. P5 remains **NOT_RUN**; native provider qualification remains **BLOCKED**.

## Result

The Go oracle passed **51/51** vectors. The exact published native comparator passed **51/51** stdin comparisons, including complete stage, error category, target-request count, verified result and resulting in-memory trust state. This expands the previous 31-vector corpus by 20 cases. No differential mismatch was confirmed.

The native executable was the existing baseline image, SHA-256 `e4fce9aedb89fff729ff810c90465502f4d5793374e8d6b46ac4ec745659e378`; its digest matches the prior run record. The source verifier subtree at the baseline is unchanged from implementation commit `1c3bbdb54b153e91517a57067fa4d5c978580021`. The stdin mode was used because the file-based native runner hardcodes exactly 31 vectors. That runner and the verifier were not edited.

For the retained oracle-only generation from this run, the 51-vector scratch corpus SHA-256 is `afc0baf913646da23d1c5bbc200d66d3b74404385b453a544ae0d1c50396a756`. Keys and signatures are regenerated on every test invocation, so later runs produce different corpus bytes while preserving the same named cases and oracle decisions.

The new disposable cases cover:

- Root successor threshold shortfall; duplicate unauthorized signature IDs; a malformed unauthorized signature type; and the independently reported unsupported `spec_version` major.
- Expiry before year 1, invalid month, wrong JSON type, non-UTC offset and fractional seconds; an `int64` maximum role/promotion version boundary.
- Signed UTF-8 extension keys and quote, slash and newline escaping; a large extension integer that Go's typed canonical round trip rejects as a signature mismatch; and an over-limit timestamp document.
- Correct, incorrect and unsupported SHA-512 snapshot-link declarations; correct SHA-512 target verification, payload mismatch and unsupported target hash.
- Assignment target digest mismatch.

The prior S12 prefix probes for duplicate authorized signatures, duplicate unauthorized IDs, malformed unauthorized signatures and `spec_version: 99.0.0` are represented by this expanded suite. All corresponding current full-verifier comparisons passed. Those earlier prefix observations remain findings about the earlier reviewed prototype; this result does not retroactively alter that record.

## Classification

| Check | Result | Scope |
| --- | --- | --- |
| Go differential oracle | **PASS** | 51/51 generated vectors using go-tuf v2.6.0 and disposable signing keys. |
| Native stdin differential | **PASS** | 51/51 complete result/state comparisons against the exact published comparator binary. |
| Scoped Go release/TUF tests | **PASS** | `go test -mod=readonly -count=1 ./release/policy/... ./tests/security/release/tuf`. |
| Scoped Go vet | **PASS** | `go vet -mod=readonly ./release/policy/... ./tests/security/release/tuf`. |
| Diff whitespace check | **PASS** | `git diff --check`. |
| Confirmed native differential mismatches | **0** | No expected/actual mismatch among the 51 vectors. |
| Native provider qualification/cutover | **BLOCKED** | ADR-005 still selects Go TUF; this test-only evidence is not provider, package or release qualification. |
| P5 composed standalone acceptance | **NOT_RUN** | No service, helper, runtime, network, launch or live S09 work was performed. |

## Reproduction

Run from the repository root in the Windows QA environment with the pinned Go 1.27.4 and the baseline comparator binary available. The file-based native runner must not be used for this 51-case corpus because it requires exactly 31 cases.

```powershell
$worktrees = Split-Path -Parent (git rev-parse --show-toplevel).Trim()
$go = Join-Path $worktrees 'standalone-s09/out/s09-helper-tools/go-extract/go/bin/go.exe'
$exe = Join-Path $worktrees 's09-native-tuf-extend/out/s09-native-tuf-extend/build-baseline/native_tuf_profile_test.exe'
$repo = (git rev-parse --show-toplevel).Trim()
$corpus = Join-Path $repo 'out/s09-native-tuf-expanded.json'
Remove-Item -LiteralPath $corpus -ErrorAction SilentlyContinue
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
$env:MOTCHI_NATIVE_VERIFIER_CORPUS = $corpus
& $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Go oracle failed' }
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_CORPUS -ErrorAction SilentlyContinue

if ((Get-FileHash $exe).Hash.ToLowerInvariant() -ne 'e4fce9aedb89fff729ff810c90465502f4d5793374e8d6b46ac4ec745659e378') { throw 'Unexpected native comparator image' }
$env:MOTCHI_NATIVE_VERIFIER_TEST_EXE = $exe
& $go test -mod=readonly -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Native stdin differential failed' }
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue

& $go test -mod=readonly -count=1 ./release/policy/... ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Go release/TUF tests failed' }
& $go vet -mod=readonly ./release/policy/... ./tests/security/release/tuf
if ($LASTEXITCODE -ne 0) { throw 'Go vet failed' }
git diff --check
```

Signing keys are generated per run and remain in process memory. The optional ignored `out/s09-native-tuf-expanded.json` is generated with mode `0600`; it contains only public synthetic metadata and disposable state. The environment-specific tool paths above reproduce this recorded workstation run.

## Findings and remaining limits

The tested full verifier matches the Go policy for all newly added envelope, time, hash and assignment cases. The S12 findings remain useful regression targets, but no current mismatch was observed here. Prioritize a fresh independent review of canonical signed-byte parity and type boundaries before any provider proposal; this corpus does not qualify every JSON extension or numeric lexeme.

Clock-regression and expiry-equality state cases remain in the existing eight native state fixtures and were not duplicated. Same-ordinal renewal, forward promotion, changed-channel same-ordinal refusal and full resulting state are covered by existing differential cases. A cross-channel accepted-floor transition, exhaustive numeric boundaries, all metadata digest families, aggregate/signature-count resource stress, fuzzing, upstream TUF conformance, durable/cross-process state, package Q12, Q10/Q11 and live S09 remain **NOT_RUN** or outside this assignment. Keep Go TUF as the active policy/provider and keep P5 **NOT_RUN**.

**Provenance:** independently authored test mutations and disposable fixtures, using the repository's existing Go TUF v2.6.0 dependency and pinned toolchain inputs. No A/B source or production material was used. No verifier source, Go verification policy, shared contract, helper, service or release configuration changed.
