# Reference A notice

Files in this directory listed below are adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `include/motchi/config/config_store.h`, `src/config_store.cpp` | `native/src/app/config_store.h`, `native/src/app/config_store.cpp` | `a330005b98f65df1a1e295934b650bfe9a7e58cbd91991dee9a5c553aa517f6a`, `65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0` | Adapted: `ConfigStore`, `LoadResult`, snapshot/save/preset shape and apply logic kept; scoped root, injectable file system, writer lock, future-schema protection, store-level coalescing, import, recoverable delete added. `ColumnState`/`GuiState` moved to `client/runtime/model` |
| `include/motchi/config/persistence.h`, `src/persistence.cpp` | `native/src/app/persistence.h`, `native/src/app/persistence.cpp` | `f970fa4b1554b6bde35bbccfcf38ab8fd57d9650b89f670c01ea0e5c2badf3a8`, `1720e93255be7d3ebf76d585ec3c9b4bcd02041f2f58930287c62f539c4e5237` | Adapted: `Mailbox`, `PersistenceWorker` names and start/submit/flush/stop, post/drain/close shapes kept; reimplemented on `std::jthread`/`std::mutex`, bounded, admission closed on stop, no wake after close; A's module-pinned thread and per-slot `submitLatest` not carried over |
| `include/motchi/config/atomic_write.h`, `src/atomic_write.cpp`, `src/file_system_win.cpp`, `include/motchi/config/file_system.h` | `native/src/app/config_store.cpp` (`writeFileAtomic`, `readFileBounded`) | `65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0` | Adapted: bounded read, write-through temp + `FlushFileBuffers`, `ReplaceFileW` with backup, `MoveFileExW` write-through, transient-error retry. Exclusive temp names, reparse-point refusal, partial-replace recovery, orphan cleanup, writer lock and the injectable interface are new |
| `include/motchi/config/schema.h`, `src/schema.cpp` | `native/src/app/config_store.cpp` (`parseVersioned`, `isValidPresetName`) | `65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0` | Adapted: version rules (absent means 1) and name alphabet kept; reserved device names, member sanitiser added |

Independently authored (no reference source): `scoped_root.h`/`scoped_root.cpp`.

## MIT License (reference A `LICENSE`, SHA-256 `207edcb3a6b6afe03be316c0d7462ae8194a03218410f421ec63f3e279581352`)

```text
The MIT License (MIT)

Copyright (c) 2026 The Motchi authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```
