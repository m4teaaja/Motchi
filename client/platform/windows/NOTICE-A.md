# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `include/motchi/platform/unique_handle.h`, `include/motchi/platform/com_ptr.h`, `include/motchi/platform/win32.h` | `native/src/core/platform.h` | `4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6` | Adapted: split into separate headers; `UniqueHandle` unchanged apart from `release()` |
| `include/motchi/platform/clock.h` | `native/src/core/clock.h` | `917a983a937565cc1a1b04d0d036868b082411469e3508d734ad4568ec7a68d2` | Adapted: nanosecond conversion without overflow added |
| `include/motchi/platform/utf16.h`, `src/utf16.cpp` | `native/src/core/utf.h`, `native/src/core/utf.cpp` (`toWide`, `fromWide`) | `67778e287edf2b4c176620050964c6acbab585e858d7f1d3991ee3bdccdadefa`, `0d8768860d83726264f255eb9948a509ce7efcb2d77e6818d6b7cd70b4b76800` | Adapted: lossy conversions kept; strict, size-bounded variants added |
| `include/motchi/platform/bounded_queue.h` | `native/src/core/event_queue.h` | `aaa3299a1bdc634e29d4bd877835ca7e7c1dfab9c8e56e5230247b271fc34f5b` | Adapted: include paths, `valid()` for event creation failure |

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
