# Visual fixture records for the renderer (S02). Test-only. Same adapter lanes as tests/integration/gfx.
motchi_add_gpu_test(visual_gfx_capture
    SOURCES test_visual_capture.cpp
    LIBS motchi_runtime_overlay windowscodecs ole32
    CASES fixed-geometry-capture)
