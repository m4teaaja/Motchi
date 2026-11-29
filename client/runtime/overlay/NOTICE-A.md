# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29 (S02, GFX-02). Reference B was read for intent only (failure isolation and host-state restoration in its GL render context; OD-06); nothing from B is copied here.

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `include/motchi/overlay/frame_scheduler.h` | `native/src/overlay/frame_scheduler.h` | `e58490b7498f745523448fd414d5bc1a3e6c0826cfaa7210062b887fe4cb243d` | Copied; include path only |
| `include/motchi/overlay/overlay_window.h`, `src/overlay_window.cpp` | `native/src/overlay/overlay_window.h`, `native/src/overlay/overlay_window.cpp` | `51e00fc9e52eebe9834a950240afae78cf5e4161a7fdb0914ab20a0a307ad34a`, `11f6eac78d2a5658132aeae2015326f75eada93ab820d292338e1bb59c3de60a` | Adapted: owned by the target window (no `WS_EX_TOPMOST`), external `WM_CLOSE` ignored, hidden state kept across owner restore, per-thread hook routing instead of a process global, surface size/DPI/focus from the host snapshot |
| `include/motchi/overlay/overlay.h`, `src/overlay.cpp` | `native/src/overlay/overlay_host.h`, `native/src/overlay/overlay_host.cpp`, `native/src/overlay/api.h`, `native/src/overlay/api.cpp` | `5414d8c9b74dd221d9136d254d83985d99cdf7a4e48a2d7d0476209ea3ad0035`, `c66d061528a82770c4ba349547d2b9fbb4afb91a87a950a244beb260d1ca22fb`, `dff3e74c70dac4e356fd9b675017131b565324ec6fe2fcdc63c9ae4620690935`, `75aa6c7c5db66d9c7741947bed5f3b5c93d2c5b212260aa6c379bea94bef47ac` | Refactored: render loop, wait set, scheduling, region logic, frame path, surface retention, device loss/recreation and retire-before-free kept; process-global instance, ClickGUI/model/persistence glue, development commands and fault injection removed; Runtime V1 surface/frame/stop semantics, content-provider seam, bounded quiescence with quarantine and lifecycle trace added |
| `include/motchi/overlay/recovery_policy.h`, `src/recovery_policy.cpp` | `native/src/overlay/overlay_host.cpp` (`onRenderStatus`, `retryGpu` and their constants) | `c66d061528a82770c4ba349547d2b9fbb4afb91a87a950a244beb260d1ca22fb` | Adapted: extracted into a pure state machine; bounded device-loss budget added |
| `include/motchi/overlay/pinned_thread.h`, `src/pinned_thread_win.cpp` | `native/src/core/thread.h`, `native/src/core/thread.cpp` | `205a0da470dfa62b963745121c3781273c7ca379090307800e00df08c94b82c6`, `dca7b2d997b3d4c4d4c6c4fbd42d9aad501e4294f48500d133395877a7aa17ca` | Adapted: Windows half of the pinned thread on top of `motchi::core::ThreadStart` |

Independently authored (no reference source): `include/motchi/overlay/content.h` (the seam's shape follows the A layer protocol described in its header), `include/motchi/overlay/surface_state.h`, `src/surface_state.cpp`.

Read for behavior only, not copied: `native/src/overlay/hud_layers.{h,cpp}` (`e8ebde638f0d8115f8b87d352ec7feba076e9a79c36fc1ae595a7e63d4f6d375`, `0716597ef1d81dc3ec7a99e62ed4c205c207743bbb2d3dcd0aaf03606b9fc91e`): the toast and performance layers depend on S01's `ui::Layer` and are left to S01/S04 as content providers.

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
