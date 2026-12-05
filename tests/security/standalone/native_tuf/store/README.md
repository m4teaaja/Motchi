# Native standalone QA trust-state store adapter

This is an isolated test-only Windows adapter. It is not referenced by the repository build or any shipping target. Tests inject a disposable directory; they do not call `ResolveLocalAppData`.

The adapter opens the resolved directory with `FILE_FLAG_OPEN_REPARSE_POINT`, checks its final DOS path against the requested absolute path to reject ancestor redirection, then retains that handle and identity. It uses `GetFileInformationByHandleEx(FileIdInfo)` and `FILE_STANDARD_INFO` for object identity and link count, and `GetSecurityInfo` for the protected DACL and current-user owner. Newly created lock/temp files receive the protected current-user and SYSTEM ACL atomically through `SECURITY_ATTRIBUTES`, before their names become visible. The lock handle omits `FILE_SHARE_DELETE` but does not request `DELETE`; concurrent adapter writers can therefore open the same lock object while unrelated deletion/replacement remains blocked. Tests cover two-second contention, cancellation and directory/lock pinning. Temporary bytes are written with `WriteFile` and flushed with `FlushFileBuffers`.

After the OS lock is acquired, the adapter reads the existing committed bytes and invokes the required caller validation callback while still holding the lock. The caller retains codec, environment/root binding and transition policy ownership; it must validate the supplied snapshot before allowing publication. The committed snapshot handle denies write sharing until replacement. Existing enrollment markers return `STATE_EXISTS` without replacement. Missing destinations are checked again immediately before publication, and use a non-replacing rename so a newly appeared name is not overwritten.

Publication calls `NtSetInformationFile` on the pinned temporary handle with `FileRenameInformationEx` (class 65), `RootDirectory` set to the pinned directory handle, and the relative committed name. Existing validated destinations use replace-if-exists and POSIX semantics; absent destinations omit replace-if-exists so a late collision fails closed. POSIX semantics are needed because the adapter holds the existing committed record open while it is replaced. The Win32 wrapper `SetFileInformationByHandle(FileRenameInfo)` returned `ERROR_INVALID_PARAMETER` (87) on this host for a non-null `RootDirectory` and is not used. There is no path-only fallback. The native entry point and structure follow the Windows Driver Kit documentation; its stability for user-mode callers is a review point for this test-only adapter. The rename does not atomically compare the existing destination identity with the pinned record identity; that comparison remains a pre-replacement check with a same-user race window.

A refused replacement performs exactly one diagnostic reopen, records its outcome and native status, and stays `STATE_DURABILITY_UNCERTAIN`. One fixture observed the old record, but the contract permits either complete snapshot after the replacement primitive is invoked; tests must not generalize that observation.

The adapter does not demonstrate crash atomicity or directory-namespace durability, so it never returns qualified `SUCCESS`. `FlushFileBuffers` flushes file data; neither it, `FILE_FLAG_WRITE_THROUGH`, nor a successful rename alone makes the directory entry durable across power loss. Symlink fixture availability is host-dependent and may be **BLOCKED** by Windows policy.

`Load` is the read-only startup transaction. It checks admission before creating/opening the lock, reports an absent environment directory as `STATE_MISSING/LOCKED_READ`, validates the marker before opening/reading the record, and retains both committed file handles through codec, binding, clock and applicability-expiry checks. It requires a caller-supplied trusted current time, rejects an earlier-root `RotateRootOnly` result for ordinary startup, and rechecks both committed names against their pinned identities before success. It does not expose persisted byte vectors. The V1 record carries applicability expiry but not authenticated TUF role expiries; those role expiry checks must be supplied by a future caller/contract seam before startup can claim that coverage. See `tests/security/standalone/native_tuf/transaction` for its isolated executable; configure it with the same pinned `vcvars64.bat`, CMake, Ninja, SDK and local `out/deps/json` settings as this target.
## Configure and run

Use the codec README's locked VS 2022 BuildTools `vcvars64.bat`, CMake 3.31.6, Ninja 1.12.1, the repository's `out/deps/json`, and disconnected FetchContent settings:

```powershell
cmake -S tests/security/standalone/native_tuf/store -B out/native-tuf-store -G Ninja `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$PWD/out/deps/json" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build out/native-tuf-store --config Release
out/native-tuf-store/native_tuf_store_test.exe
```
