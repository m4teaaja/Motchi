motchi_add_test_executable(visual_clickgui_geometry
    SOURCES geometry.cpp LIBS motchi_runtime_clickgui
    ARGS "${CMAKE_CURRENT_SOURCE_DIR}/baseline/reference-a.txt")
set_tests_properties(visual_clickgui_geometry PROPERTIES LABELS "ui;visual")

motchi_add_gpu_test(visual_clickgui_render
    SOURCES render.cpp LIBS motchi_runtime_clickgui motchi_runtime_overlay
    WARP_ONLY_CASES capture)
set_tests_properties(visual_clickgui_render.warp.capture PROPERTIES LABELS "ui;visual;gfx;gpu-warp;desktop")
add_test(NAME visual_clickgui_render.warp.pixel-parity
    COMMAND powershell.exe -NoProfile -NonInteractive
    -File "${CMAKE_CURRENT_SOURCE_DIR}/Build-Reference.ps1"
    -CaptureExecutable "$<TARGET_FILE:visual_clickgui_render>")
set_tests_properties(visual_clickgui_render.warp.pixel-parity PROPERTIES
    TIMEOUT 300 RUN_SERIAL TRUE LABELS "ui;visual;gfx;gpu-warp;gpu-hw;desktop")
