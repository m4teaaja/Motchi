# Reference A notice

Files in this directory listed below are copied from or adapted from reference A (the native Motchi source snapshot identified in [docs/research/SOURCE_REPOSITORY_AUDIT.md](../../../docs/research/SOURCE_REPOSITORY_AUDIT.md)). Reference A is licensed under the MIT License reproduced below; its copyright and permission notice are retained. Reference A's own THIRD_PARTY_NOTICES.md (SHA-256 `781eb1b3fde628a0d1765a629b3f5ce3d71c305f4527d5e5219ccacdf8870713`) lists no third-party material for these files. Paths are relative to the reference A root; digests are SHA-256 of the source bytes as read on 2026-11-29 (S02, GFX-01). The digests of the six renderer sources match the files that B Session 02G compiled unmodified into a live game process (findings, "Source and evidence identity").

| Product file | Reference A source | Source SHA-256 | Relationship |
| --- | --- | --- | --- |
| `shaders/ui.hlsl` | `native/src/gfx/shaders/ui.hlsl` | `4cd55237b71de56d2384ae6388cd42ee0b6f378f0779656fbf33172251581d10` | Copied byte for byte (same digest) |
| `include/motchi/gfx/gpu_types.h` | `native/src/gfx/gpu_types.h` | `232fa66a373489d0fa2fe40b141642a9fac59b370c5f646ae0095b547c24dbe9` | Copied; `offsetof` layout assertions added |
| `include/motchi/gfx/draw_list.h`, `src/draw_list.cpp` | `native/src/gfx/draw_list.h`, `native/src/gfx/draw_list.cpp` | `d3d8caf7e7fcdcb1dd92305adf706222b03f17860f44e2965d38d6a4111395fc`, `e51941caf0019e72715e48b98d9bbbe9da0451f98e32fdc2cfe27fad4e0d9212` | Copied; include paths only. Public API unchanged |
| `include/motchi/gfx/gpu_device.h`, `src/gpu_device.cpp` | `native/src/gfx/gpu_device.h`, `native/src/gfx/gpu_device.cpp` | `923bfde26dac2aa46a0d2f7f5d40a4e814b1830a1eeadc2740e020eabe73802c`, `f25e83cdb5f6063003f089ea1ac47c4f87e1d12b059aa035b3955412ad6632c9` | Adapted: instance-owned diagnostics; explicit adapter policy (hardware default as in A, WARP for test runners); adapter identity and wait counters; development fault injection (`simulateLoss`, `injectWaitTimeouts`) removed from the shipping class |
| `include/motchi/gfx/composition_surface.h`, `src/composition_surface.cpp` | `native/src/gfx/composition_surface.h`, `native/src/gfx/composition_surface.cpp` | `eb6c9090934a421dedca54015de636f35c3ec16213d93b4dbb8e468e712dc56a`, `7303455dfe0adb5e43065db27845c41b7af068be3f0aa1d9a7e95f12b9d0e127` | Adapted: include paths, instance-owned diagnostics. Swap chain, DirectComposition and buffer logic unchanged |
| `include/motchi/gfx/renderer.h`, `src/renderer.cpp` | `native/src/gfx/renderer.h`, `native/src/gfx/renderer.cpp` | `7152408194030466e2f6c255ae82da49387cf47db7968ad5afb6409b5f36c5b6`, `ebfe22836b6887ca786919b0ebd92b0bd2fca257f5adfc3154e4915dd94778d4` | Adapted: include paths, instance-owned diagnostics, evidence counters (`RendererStats`, `valid()`). Pipeline, frame slots, fence gating, atlas upload and draw unchanged |
| `include/motchi/gfx/text_system.h`, `src/text_system.cpp` | `native/src/gfx/text_system.h`, `native/src/gfx/text_system.cpp` | `3ca13c98643c20624026e25757ab38cb31ad2bc9b4690f39c250f52941753a6c`, `f115cd09e6b697d2f9572db0931e2b90ed5a7a210ee3c5e5a58248abd418cc28` | Adapted: include paths, optional diagnostics on `create`, resolved-family record (`family`, `monoFallsBackToRegular`); shelf and rasterizer scratch capacity reserved at `create` (A reserved 64 shelves) so warm frames do not grow them. Public API otherwise unchanged |
| `cmake/MotchiShaders.cmake` | `native/cmake/Shaders.cmake` | `e35b2f4b91dd9a8dd99a2e76e3dc22c07f8ef497e9fe1b20a8adf456e62f9d29` | Adapted: FXC verified against the toolchain lock; same compiler flags |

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
