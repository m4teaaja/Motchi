# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `include/motchi/model/setting.h`, `src/setting.cpp` | `native/src/app/setting.h`, `native/src/app/setting.cpp` | `d7fa5819b759045edd1a5b7e6d3cdd56944d7219b9d41774dbf57a720a952080`, `18d437490f197c1a90eb2b4dd7a20b5e0a40a9da6711beba411b3cf8a22356b3` | Adapted: include paths; native ID validation on registration; constructor normalisation (range bounds, option lists, text); strict UTF-8 text; guarded numeric conversion on load. Class names, kinds and quantisation unchanged |
| `include/motchi/model/module_registry.h`, `src/module_registry.cpp` | `native/src/app/module_registry.h`, `native/src/app/module_registry.cpp` | `6c0318101e4a5c16ef254e77cdc37d662689aa0e1de8967b1418d1ce8e044692`, `dd88cf79a56396997eed956531d187ef1969b51804961404cfe645150cdcf8e2` | Adapted: ID validation and duplicate rejection; per-module default enabled state; HUD flag; `hasBind()`. Public names and semantics unchanged |
| `include/motchi/model/notifications.h`, `src/notifications.cpp` | `native/src/app/notifications.h`, `native/src/app/notifications.cpp` | `2f532fe474e0297424da32eb1a6316d0508ae777dd46498d661850388e58f261`, `c85eaa564ee47597dba11e8769414dbc789c95a3c929695c65a04988a1d99af3` | Adapted: code-point-safe truncation and sanitising; replace path bounded; finite-time guard |
| `include/motchi/model/demo_modules.h`, `src/demo_modules.cpp` | `native/src/app/demo_modules.h`, `native/src/app/demo_modules.cpp` | `65d4d5a6fffd42d8ad284f62b3b76dbec24173b178ef2e08cac5aeeebf4077f3`, `ee473db7ffd0f6318d509e7c0f6ed0a89c28e8b738fa0762df6a8cebaca57489` | Adapted: `perfMonitor` development setting removed; FPS Display registered; include paths |
| `include/motchi/model/gui_state.h` | `native/src/app/config_store.h` (`ColumnState`, `GuiState`) | `a330005b98f65df1a1e295934b650bfe9a7e58cbd91991dee9a5c553aa517f6a` | Moved into the model; members unchanged |

Independently authored (no reference source): `ids.h`/`ids.cpp`, `frame_sample.h`/`frame_sample.cpp`, `fps_display.h`/`fps_display.cpp`. The FPS Display module follows reference B's observable behaviour only (module name, setting names, "n FPS" readout, HUD behaviour); nothing from B was copied in S03. OD-06 subsequently authorized relevant first-party reuse with provenance.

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
