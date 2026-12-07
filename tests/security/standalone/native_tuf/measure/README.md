# MOT-004 qualification measurement procedure

Status: procedure only. No qualifying measurements have been collected in this
worktree because the pinned native build toolchain is unavailable in this
execution environment. Do not treat this procedure or the earlier aggregate
work test as qualification evidence.

## Required matrix

Run each row as a distinct generated request against both the Go oracle and the
native `verifyBounded` test executable. The two sides must match on accepted,
stage, and error. Preserve each mismatch in the run record.

| Dimension | limit-1 | limit | limit+1 |
| --- | --- | --- | --- |
| Authorized keys per role | 31 | 32 | 33 |
| Detached signature checks | 351 | 352 | 353 |
| Total canonical bytes | 1,048,575 | 1,048,576 | 1,048,577 |
| Consecutive root rotations | 1 | 2 | 3 |
| Signed bytes checked | 16,777,215 | 16,777,216 | 16,777,217 |
| Observed wall-time target | 999 ms | 1,000 ms | 1,001 ms |
| Observed CPU-time target | 749 ms | 750 ms | 751 ms |

Also run one combined exact-limit request; late-threshold success; failure of
the old-root threshold; failure of the new-root threshold; and rejection of a
noncanonical key. For every request, run at least 20 cold samples, each in a
new process. Measure process wall duration, process CPU duration with
`GetProcessTimes` (or finer), and peak working set. Report median, nearest-rank
p95, and maximum. Keep setup/key generation outside the timed child-process
interval and hash the exact request bytes.

Time values are observed duration bands, not input acceptance boundaries. The
provisional time targets change no verifier policy; do not synthesize timing
by sleeping inside the verifier or report time-target rows as rejection
expectations. Report the measured distribution for each workload and compare
its tail and maximum with the stated budget.

Capture verifier source commit and binary SHA-256, CPU model, Windows edition
and build, MSVC toolset and SDK, CMake/Ninja versions, Go version, and SHA-256
of the libsodium static library. Record exact work counters emitted by the
verifier. Where no counter is emitted (notably Go-oracle internal work and
OS-reported allocation totals), mark it NOT_OBSERVABLE; do not infer a count
from input size.

The host must be the declared minimum supported host before qualification can
pass. Calculate reserve using the worst observed per-case p95 and maximum
against 750 ms CPU and 1,000 ms wall targets. This workstation is not the
declared minimum host. Measurements here can characterize this host only and
cannot pass MOT-004.
