# ClickGUI reference A baselines

`reference-a.txt` is output from the original A UI, model, config, draw list and
DirectWrite code. The independently authored driver uses the same
positive-viewport scale expression as A's
`OverlayHost::autoScale` and `finalScale`. It creates its own read-only visual
fixture and uses A's layout, refresh and hit-test entry points. The product
test compiles the same driver against the public product libraries. Its
fixed catalog isolates UI geometry from the intentional S03 catalog changes.

From the worktree root in the pinned MSVC x64 environment, set
`MOTCHI_REFERENCE_A` to the read-only A root or use a disposable `out/ref-a`
copy as the fallback.

~~~powershell
powershell -NoProfile -File tests/visual/clickgui/Build-Reference.ps1
ctest --preset windows-msvc-debug -R '^visual_clickgui_geometry$'
~~~

The script copies the 60 needed source and header files to disposable storage
under `out/` and checks every copy against the committed
`reference-inputs.sha256` before compilation. That manifest also records
historical inputs such as the overlay source that supplied the scale expression.
The script uses the pinned MSVC x64 compiler/linker and Windows SDK. The manual
command writes `reference-a.txt`, `reference-a.draws` and the verified subset of
the manifest as `verified-inputs.sha256` under `out/s01-reference/`.

The driver records the RGBA palette, scale and font sizes, viewport-space
layer/module/widget rectangle edges, visible non-glyph clip rectangles,
layer opacity and center hit-map outcomes. It exercises all combinations
of 854×480, 1920×1080, 2560×1440 and 3840×2160 at 100%, 125%, 150% and 200%
DPI. The clock advances explicitly to five landmarks. Those are opening
at 1/15 s, module expansion at 1/30 s and settled, then control expansion
at 1/30 s and settled. Rectangles allow at most 1 physical pixel per edge.
Palette, hit outcomes, metric and opacity records compare exactly at
the recorded precision. Glyph quad bounds are font-dependent and excluded
from this CPU geometry comparison.

## WARP pixel parity

The same A driver emits `reference-a.draws` from a fresh 854×480, 100% DPI
fixture. It contains translated A draw instances and the A glyph atlas
after the final landmark. Replay those bytes with S02's locked shader,
WARP adapter and DComp swap chain. Capture the product fixture through
the same path from the same view and animation state.

~~~powershell
ctest --preset windows-msvc-debug -R '^visual_clickgui_render\.warp\.pixel-parity$' -V
~~~

The gate regenerates the A replay and captures both frames in the current
environment. It compares all 1,639,680 bytes of the tightly packed, top-down,
premultiplied 854×480 BGRA8 buffers, with zero excluded pixels. A mismatch
reports the two SHA-256 values and the first differing byte or unexpected
buffer sizes. Missing reference inputs or pinned tools report BLOCKED (exit 3).
The `gpu-hw` label keeps this desktop lane excluded from hosted CI. The
`gpu-warp` capture smoke still checks render batches, readback dimensions,
coverage and premultiplication.

The following SHA-256 values are historical evidence. In each session the
A replay and product bytes matched. Font and glyph atlas rasterization differs
across sessions, even on the same Windows 11 machine and WARP build
(`d3d10warp.dll` 10.0.26100.9818). The capture used DirectWrite 10.0.26100.1,
S02 text gamma 0.82, Segoe UI Regular/Semibold, Segoe Fluent Icons and Consolas.

| Environment | Matching A replay and product SHA-256 |
| --- | --- |
| A, Codex sandbox account | `460d0e02be215ce3161c7d11233f43c05a186f691f3433bb548c3189395c321d` |
| B, lead's interactive session | `25203072c6f1cedbdf7e1fae8dbf79e28d2d2009bb86cb07bde71cc2287185c6` |

Independent approval of the capture profile is pending.
