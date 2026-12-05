# Native standalone QA trust-state store adapter

This is an isolated test-only Windows adapter. It is not referenced by the repository build or any shipping target. Tests inject a disposable directory; they do not call `ResolveLocalAppData`.

The adapter uses `CreateFileW` handles opened with `FILE_FLAG_OPEN_REPARSE_POINT`, `GetFileInformationByHandleEx(FileIdInfo)` and `FILE_STANDARD_INFO` for object identity and link count, `GetSecurityInfo` for protected DACL inspection, `SetSecurityInfo` for explicit current-user and SYSTEM ACLs on newly created lock/temp files, and `LockFileEx` for the cross-process exclusive writer lock. Its lock poll honors cancellation and the earlier of the supplied deadline and two seconds. Temporary bytes are written with `WriteFile`, flushed with `FlushFileBuffers`, and replacement is attempted with `SetFileInformationByHandle(FileRenameInfo)` using the pinned temporary handle and retained directory handle. Reopen checks the temp file ID and exact bytes.

The file `FlushFileBuffers` call flushes file data. This implementation has no qualified NTFS directory-namespace durability step and therefore never reports `SUCCESS`; after any replacement result it returns `STATE_DURABILITY_UNCERTAIN`. It does not claim that `FlushFileBuffers`, `FILE_FLAG_WRITE_THROUGH`, or the replacement call alone makes the directory entry durable across power loss.

The handle-relative rename has not succeeded on this host. Both the initial `FileRenameInfoEx` experiment and the current `FileRenameInfo` call returned `ERROR_INVALID_PARAMETER`. The test consequently reports post-replacement boundaries `NOT_RUN`. Do not replace this with a path-only rename or weaken path checks to make the test pass. Resolve the handle-relative primitive with a documented, qualified Windows/NTFS protocol before claiming publication support.

## Configure and run

Use the codec README's locked VS 2022 BuildTools `vcvars64.bat`, CMake 3.31.6, Ninja 1.12.1, the repository's `out/deps/json`, and disconnected FetchContent settings:

```powershell
cmake -S tests/security/standalone/native_tuf/store -B out/native-tuf-store -G Ninja `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$PWD/out/deps/json" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build out/native-tuf-store --config Release
out/native-tuf-store/native_tuf_store_test.exe
```
