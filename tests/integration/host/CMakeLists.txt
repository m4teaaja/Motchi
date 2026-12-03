motchi_add_test_executable(integration_host SOURCES session.cpp
    LIBS motchi_standalone_desktop motchi_standalone_runtime motchi_runtime_config NO_TEST)
foreach(case lifecycle readiness reentrancy quarantine input samples review-pairing review-release review-overflow review-window review-worker-stop)
    add_test(NAME integration_host.${case} COMMAND integration_host ${case})
    set_tests_properties(integration_host.${case} PROPERTIES LABELS "integration;host" TIMEOUT 15)
endforeach()
add_test(NAME integration_host.review-checkpoint COMMAND integration_host review-checkpoint "${CMAKE_BINARY_DIR}")
set_tests_properties(integration_host.review-checkpoint PROPERTIES LABELS "integration;host" TIMEOUT 15)

motchi_add_test_executable(integration_host_overlay_lifetime SOURCES overlay_lifetime.cpp
    LIBS motchi_runtime_overlay dbghelp NO_TEST)
target_include_directories(integration_host_overlay_lifetime PRIVATE "${CMAKE_SOURCE_DIR}/tests/integration/gfx")
target_compile_definitions(integration_host_overlay_lifetime PRIVATE MOTCHI_GFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
foreach(lane warp hw)
    if(lane STREQUAL "warp")
        set(_adapter warp)
        set(_gpu_labels "gpu-warp;gpu-hw")
    else()
        set(_adapter hardware)
        set(_gpu_labels "gpu-hw")
    endif()
    add_test(NAME integration_host.overlay-lifetime.${lane}
        COMMAND integration_host_overlay_lifetime --adapter ${_adapter} --case overlay-lifetime)
    set_tests_properties(integration_host.overlay-lifetime.${lane} PROPERTIES
        LABELS "integration;host;desktop;${_gpu_labels}" TIMEOUT 90 RUN_SERIAL TRUE)
endforeach()
