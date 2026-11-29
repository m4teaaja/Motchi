motchi_add_test_executable(visual_host_desktop SOURCES desktop.cpp
    LIBS motchi_host_common motchi_standalone_runtime motchi_platform_windows motchi_runtime_core
         motchi_runtime_config user32 gdi32 dwmapi NO_TEST)
motchi_add_test_executable(visual_host_parity_cpu SOURCES pixel_parity.cpp LIBS motchi_runtime_ui NO_TEST)
foreach(case settle diagnostics stalled-counter)
    add_test(NAME visual_host_parity_cpu.${case} COMMAND visual_host_parity_cpu ${case})
    set_tests_properties(visual_host_parity_cpu.${case} PROPERTIES LABELS "host;visual" TIMEOUT 15)
endforeach()
add_test(NAME integration_host.hw.composition
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --smoke)
set_tests_properties(integration_host.hw.composition PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME integration_host.hw.blocked-worker
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}" --oplock)
set_tests_properties(integration_host.hw.blocked-worker PROPERTIES TIMEOUT 25 RUN_SERIAL TRUE
    LABELS "host;integration;gpu-hw;desktop")
add_test(NAME visual_host_desktop.hw.pixel-parity
    COMMAND visual_host_desktop "${MOTCHI_TEST_DIR}/evidence/host" "${CMAKE_BINARY_DIR}")
set_tests_properties(visual_host_desktop.hw.pixel-parity PROPERTIES TIMEOUT 35 RUN_SERIAL TRUE
    LABELS "host;visual;gpu-hw;desktop")
