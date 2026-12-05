# Native standalone QA trust-state store adapter

This is an isolated test-only Windows adapter. It is not referenced by the repository build or any shipping target. Tests inject a disposable directory; they do not call `ResolveLocalAppData`.

The adapter uses `CreateFileW` handles opened with `FILE_FLAG_OPEN_REPARSE_POINT`, `GetFileInformationByHandleEx(FileIdInfo)` and `FILE_STANDARD_INFO` for object identity and link count, `GetSecurityInfo` for protected DACL inspection, `SetSecurityInfo` for explicit current-user and SYSTEM ACLs on newly created lock/temp files, and `LockFileEx` for the cross-process exclusive writer lock. Directory and lock handles omit `FILE_SHARE_DELETE`: while they remain open, Windows sharing checks prevent deletion/recreation of the lock object and rename/deletion of the pinned directory. Tests prove that the earlier share-delete mode allows the lock path to be renamed while its handle is locked, a second lock to be acquired on a recreated path, and the directory to be renamed; the fixed adapter blocks those operations. Its lock poll honors cancellation and the earlier of the supplied deadline and two seconds. Temporary bytes are written with `WriteFile` and flushed with `FlushFileBuffers`.

Publication calls `NtSetInformationFile` on the pinned temporary handle with `FileRenameInformationEx` (class 65), `RootDirectory` set to the pinned directory handle, the relative committed name, and the flags replace-if-exists and POSIX semantics. POSIX semantics are needed because the adapter holds the existing committed record open while it is replaced. The Win32 wrapper `SetFileInformationByHandle(FileRenameInfo)` returned `ERROR_INVALID_PARAMETER` (87) on this host for a non-null `RootDirectory` and is not used. There is no path-only fallback. The native entry point and structure follow the Windows Driver Kit documentation; its stability for user-mode callers is a review point for this test-only adapter. The rename does not atomically compare the existing destination identity with the pinned record identity; that comparison remains a pre-replacement check with a same-user race window.

A refused replacement keeps the old record, performs exactly one diagnostic reopen, records its outcome and the native status, and stays `STATE_DURABILITY_UNCERTAIN`.

What this adapter demonstrates on this host: directory/file identity reads, local NTFS and ACL screening, link rejection, lock/deadline/cancellation behavior, temp-file write/flush, pre-replacement identity checks, replacement of an existing record, exact post-replacement reopen, and the fault-boundary result mapping. What it does not demonstrate: crash atomicity or directory-namespace durability, so it never returns qualified `SUCCESS`. `FlushFileBuffers` flushes file data; neither it, `FILE_FLAG_WRITE_THROUGH`, nor a successful rename alone makes the directory entry durable across power loss. Symlink rejection is **BLOCKED** here (Win32 error 1314).
## Configure and run

Use the codec README's locked VS 2022 BuildTools `vcvars64.bat`, CMake 3.31.6, Ninja 1.12.1, the repository's `out/deps/json`, and disconnected FetchContent settings:

```powershell
cmake -S tests/security/standalone/native_tuf/store -B out/native-tuf-store -G Ninja `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$PWD/out/deps/json" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build out/native-tuf-store --config Release
out/native-tuf-store/native_tuf_store_test.exe
```
