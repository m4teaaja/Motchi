# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `cmake/MotchiHardening.cmake` | `native/cmake/Hardening.cmake` | `9bd69c7bfe68445f9a34c78b897f78945a1f121a533bbbca399a178b1d24dd57` | Adapted: `/WX`, C coverage, `/ZH:SHA_256`, GCC/Clang lane, incremental linking removed |
| `../../CMakeLists.txt`, `../../CMakePresets.json` | `native/CMakeLists.txt`, `native/CMakePresets.json` | `0c4ac49941d8517647d5f9a819ecb35ed533fb69cc48976c1b697c2c341d30da`, `251bbaaabf2b47fb944d485195def685ff2dd43b227b3861a531d0a64e65fb97` | Pattern reference only (C++20, static CRT, Ninja presets). No JNI, update, bootstrap, test-hook or legacy target was carried over |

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
