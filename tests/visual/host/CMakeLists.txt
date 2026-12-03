motchi_add_test_executable(visual_host_desktop SOURCES desktop.cpp
    LIBS motchi_host_common motchi_standalone_runtime motchi_platform_windows motchi_runtime_core
         motchi_runtime_config user32 gdi32 dwmapi NO_TEST)
target_link_libraries(integration_host_overlay_lifetime PRIVATE d3d11 dxgi user32 gdi32)
motchi_add_test_executable(visual_host_parity_cpu SOURCES pixel_parity.cpp LIBS motchi_runtime_ui NO_TEST)
foreach(case settle diagnostics stalled-counter)
    add_test(NAME visual_host_parity_cpu.${case} COMMAND visual_host_parity_cpu ${case})
    set_tests_properties(visual_host_parity_cpu.${case} PROPERTIES LABELS "host;visual" TIMEOUT 15)
endforeach()
add_test(NAME integration_host.hw.composition
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --smoke)
set_tests_properties(integration_host.hw.composition PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME integration_host.runtime-stop-without-supervisor
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --no-supervisor-stop)
set_tests_properties(integration_host.runtime-stop-without-supervisor PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME integration_host.hw.runtime-cancel-or-timeout-recovery
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --oplock)
set_tests_properties(integration_host.hw.runtime-cancel-or-timeout-recovery PROPERTIES TIMEOUT 25 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME integration_host.runtime-callback-quarantine-recovery
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --callback-quarantine)
set_tests_properties(integration_host.runtime-callback-quarantine-recovery PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME visual_host_desktop.hw.pixel-parity
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}")
set_tests_properties(visual_host_desktop.hw.pixel-parity PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
    LABELS "host;visual;gpu-hw;desktop")

# The diagnostic content is rendered through the same hidden WARP lane as integration; this
# visual-lane registration keeps the OD-09 open/closed composition evidence discoverable.
add_test(NAME visual_host.overlay-lifetime.warp
    COMMAND integration_host_overlay_lifetime --adapter warp --case overlay-lifetime)
set_tests_properties(visual_host.overlay-lifetime.warp PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
    LABELS "host;visual;gpu-warp;gpu-hw;desktop")
add_test(NAME visual_host.overlay-lifetime.standalone-owner
    COMMAND integration_host_overlay_lifetime --adapter warp --case overlay-lifetime --owner-mode standalone)
set_tests_properties(visual_host.overlay-lifetime.standalone-owner PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
    LABELS "host;visual;gpu-warp;gpu-hw;desktop;foreground")
