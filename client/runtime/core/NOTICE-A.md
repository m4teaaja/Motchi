# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `include/motchi/core/geometry.h` | `native/src/core/geometry.h` | `9252bca59eb71496934377162e7b4e6ec14d7a82e18a236d95457df3ffb13882` | Copied; include guard style and provenance header only |
| `include/motchi/core/color.h` | `native/src/core/color.h` | `f71ecc1b5a7a35e98c0fd730bb098328eec86592d48598cb7779eebee7763051` | Copied; provenance header only |
| `src/color.cpp` | `native/src/core/color.cpp` | `8f9ad948f2e006c88469d957230628e384ae5331615bc92991e5cd2afbe96ff0` | Copied; include path changed |
| `include/motchi/core/utf8.h`, `src/utf8.cpp` | `native/src/core/utf.h`, `native/src/core/utf.cpp` | `67778e287edf2b4c176620050964c6acbab585e858d7f1d3991ee3bdccdadefa`, `0d8768860d83726264f255eb9948a509ce7efcb2d77e6818d6b7cd70b4b76800` | Adapted: portable code-point functions kept unchanged; strict `isValid` added; UTF-16 conversion moved to `client/platform/windows` |
| `include/motchi/core/scope_exit.h` | `native/src/core/platform.h` (`ScopeExit`) | `4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6` | Adapted: extracted without Windows headers |

| `include/motchi/core/json.h`, `src/json.cpp` | `native/src/core/json.h`, `native/src/core/json.cpp` | `8b9bbd8e4da657e552781c1717aded0633475ca91d6b49a9486b62fbdfb18792`, `19eed16bfa450a8d2438ad10ce7118af2152a0d6056e4cf7ccaf970b629dd4c7` | Adapted (S03, MOD-01/02, steward grant LD-07): include paths; strict UTF-8 input, JSON number grammar, duplicate-key rejection and a node limit added; DOM accessors and writer unchanged. Used for configuration and presets only, not for signed metadata |
| `include/motchi/core/log.h`, `src/log.cpp` | `native/src/core/log.h`, `native/src/core/log.cpp` | `73f6c52b44bc57e630710548ec34382fcf48eb6fc622158ece007bdb3da807bb`, `73f76eecbd40c0b8e13aba39e9b644d3bbbf987b72c380922d9c17222676323a` | Adapted (S02, GFX-01/02, steward grant LD-07): the process-global file logger became an instance-owned, bounded, redacting diagnostic sink mapped onto Runtime V1 `motchi_rt_diagnostic`. Kept: level set, quiet production, the 16-slot FNV-1a rate limiter and the 1 MiB per-session cap. Removed: log file, directory handling, Windows calls. Sanitizer, ring and forwarder are new |
| `include/motchi/core/thread.h`, `src/thread.cpp` | `native/src/core/thread.h`, `native/src/core/thread.cpp` | `205a0da470dfa62b963745121c3781273c7ca379090307800e00df08c94b82c6`, `dca7b2d997b3d4c4d4c6c4fbd42d9aad501e4294f48500d133395877a7aa17ca` | Adapted (S02, steward grant LD-07): portable half only (start record, exception boundary, captures destroyed before the platform releases its module pin). The Windows pinned entry is in `client/runtime/overlay/src/pinned_thread_win.cpp` |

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
