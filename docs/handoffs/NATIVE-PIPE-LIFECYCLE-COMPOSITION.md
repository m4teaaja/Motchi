# Native QA Pipe V2 lifecycle composition

**Disposition:** `REVIEWED_PASS` for the isolated helper composition. No S06/provider, shipping, or release gate advanced.

## Identity and scope

- Assigned start: `082887017104ea4f8710ce1485321914e603d5d4`.
- Source commits: `d2adce5c74d3527b569a25ef105814a9f6042ded`, reviewed correction `b954efaf93ea8f74d9fbd299b978ea2e05e947cb`, evidence wording correction `e51f75d82e14bc5927be9a3789f2411d1cfcdd4d`.
- Integrated on `codex/integration-trial-s05-s08` by merge commit `7b81d715967b07348442a254301aae6ea27e3f65`; exact source candidate tested: `7b81d715967b07348442a254301aae6ea27e3f65`.
- Changed files: `client/provisioner/native-qa/unenrolled_qa_helper.cpp` and `tests/integration/provisioner/native_qa_fixtures.py`.

The existing native QA helper now uses the existing `PipeV2Lifecycle` for generation 1 across pairing, HELLO, DEVICE_AUTH, and SHUTDOWN. Pairing, HELLO header/body, request header, and the DEVICE_AUTH body use a monotonic deadline-bound `PeekNamedPipe` read. The helper validates the HELLO offer before emitting `HELLO_ACK`. A late or incomplete auth request fails closed and retires the helper's pipe handles. This remains the unenrolled synthetic helper path: it does not add enrollment, credentials, network transport, artifact staging, or a shipping target.

No wire bytes, shared contracts, startup path, provider selection, dependency lock, or production code changed. The implementation uses existing Motchi lifecycle code and PIPE V2 goldens; no external source or fixture was copied.

## Verification

Exact candidate `7b81d715967b07348442a254301aae6ea27e3f65`, Windows x64, pinned MSVC 19.44.35230.0/toolset 14.44.35207, Windows SDK 10.0.26100.0, CMake 3.31.6-msvc6, Ninja 1.12.1, libsodium 1.0.22, and nlohmann/json 3.12.0. Existing local archives were checked against the unchanged lock; no installation or download occurred.

- Six focused `native_pipe_v2_*` CTests: **PASS (6/6)**.
- Helper `--pipe-v2-lifecycle-self-test`: **PASS**, exit code 0.
- Helper-only process/contract fixtures: **PASS**, 28 assertions, including incomplete HELLO timeout, live-before-deadline header timeout, and valid header with body withheld until after expiry.
- `git diff --check`: **PASS**.
- Full native QA smoke, startup UI flow, PE scan, runtime CET, provider parity, and shipping qualification: **NOT_RUN**.

Evidence under the candidate worktree's ignored `out/native-pipe-compose-candidate-20261207/`:

| Artifact | SHA-256 |
| --- | --- |
| Configure/build/CTest log | `1775cd6af1319b8034d0a0022b69208fcf3deb71f3999a72d88b0813260d244d` |
| CTest `LastTest.log` | `a0106aada66633263b3d670052a993aa3240a33abc3ce6159a52ad814982a087` |
| Test helper image | `ca2930f7fc9c9e78b257dded5c5236c19f6c8c20b4d3040718c51eaec38e185f` |
| Helper lifecycle self-test result | `f07abfda981ed47f74047a8ee4b209c8a4d47062593e5c8cf2d73fc974260486` |
| Helper-only fixture log | `ba53efdf846e2dda578319c09298a6e4e7b496bf4983e8555c3e7662f06985f7` |

The independent review of `b954efaf` returned `REVIEWED_PASS`; it also inspected `e51f75d` and confirmed the label describes the actual incomplete-HELLO assertion. The helper's offer-before-ACK ordering was confirmed from source. These results qualify only this test-only session composition on this host.

## Remaining gap and rollback

The helper still has no authenticated enrollment/provider state machine, native HTTP transport, server acceptance, or artifact custody. Full provider parity remains **NOT_RUN**. This package does not change the active Go helper or any shipping gate.

Rollback this candidate integration with a scoped revert of merge `7b81d715967b07348442a254301aae6ea27e3f65`; preserve the source worktree and evidence. No push or hosted CI run was made.
