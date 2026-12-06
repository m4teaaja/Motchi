# GPU/desktop integration tests for client/runtime/{gfx,overlay} (S02, GFX-01/02, Q04/Q15). Test-only.
#
# Every scenario is registered once per adapter lane:
#   gpu-warp  WARP (Microsoft Basic Render Driver): meaningful on hosted runners without a GPU; needs a
#             desktop session with DWM (label "desktop").
#   gpu-hw    the hardware adapter that drives the target window's monitor. A run without one reports
#             BLOCKED (exit code 3) and therefore fails: CI must exclude this label explicitly (see the S02
#             handoff for the proposed test-preset filter) instead of letting it skip silently.
# motchi_add_gpu_test(<exe> SOURCES ... LIBS ... CASES ... [WARP_ONLY_CASES ...] [NO_GPU_CASES ...])
# Evidence records are written to <build>/test/evidence/gfx; expected records come from tests/visual/gfx/expected.
function(motchi_add_gpu_test exe)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;CASES;WARP_ONLY_CASES;NO_GPU_CASES" ${ARGN})
    file(TO_NATIVE_PATH "${MOTCHI_TEST_DIR}/evidence/gfx" MOTCHI_GFX_EVIDENCE_DIR_NATIVE)
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}/tests/visual/gfx/expected" MOTCHI_GFX_EXPECT_DIR_NATIVE)
    motchi_add_test_executable(${exe} SOURCES ${ARG_SOURCES} LIBS ${ARG_LIBS} dbghelp NO_TEST)
    target_compile_definitions(${exe} PRIVATE MOTCHI_GFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_include_directories(${exe} PRIVATE "${CMAKE_SOURCE_DIR}/tests/unit/gfx" "${CMAKE_SOURCE_DIR}/tests/integration/gfx")
    foreach(lane warp hw)
        if(lane STREQUAL "warp")
            set(_adapter warp)
        else()
            set(_adapter hardware)
        endif()
        set(_cases ${ARG_CASES})
        if(lane STREQUAL "warp")
            list(APPEND _cases ${ARG_WARP_ONLY_CASES})
        endif()
        foreach(c ${_cases})
            set(_name "${exe}.${lane}.${c}")
            add_test(NAME ${_name} COMMAND ${exe} --adapter ${_adapter} --case ${c}
                     --out "${MOTCHI_GFX_EVIDENCE_DIR_NATIVE}" --expect "${MOTCHI_GFX_EXPECT_DIR_NATIVE}")
            set(_labels integration gfx desktop gpu-${lane})
            if(c STREQUAL "idle-ignores-unrelated-foreground")
                list(APPEND _labels foreground)
            endif()
            set_tests_properties(${_name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE LABELS "${_labels}")
        endforeach()
    endforeach()
    foreach(c ${ARG_NO_GPU_CASES})
        set(_name "${exe}.${c}")
        add_test(NAME ${_name} COMMAND ${exe} --case ${c})
        set_tests_properties(${_name} PROPERTIES TIMEOUT 60 LABELS "integration;gfx;desktop")
    endforeach()
endfunction()

motchi_add_gpu_test(integration_gfx_renderer
    SOURCES test_gfx_renderer.cpp
    LIBS motchi_runtime_overlay
    CASES adapter-on-target-monitor frame-latency-timeout-does-not-submit
          one-batch-timestamps-no-waits-no-allocations dirty-atlas-rows
          busy-slots-under-gpu-stall resize-after-idle device-removal)

motchi_add_gpu_test(integration_overlay
    SOURCES test_overlay.cpp
    LIBS motchi_runtime_overlay
    CASES ready window-identity main-window-selection external-wm-close coalescing-and-idle
          frame-rate-limit-and-animation no-allocations-after-warmup focus minimize-restore maximize-resize
          dpi-change framebuffer-tolerance surface-release-recreate device-removed-while-rendering
          device-removed-while-idle busy-fence-timeout resize-while-gpu-busy bounded-device-recovery failed-submit-signal
          target-destroyed-before-stop stop-sequence stop-quarantine stop-before-ready restart-cycles
          input-queue-attachment-observation
    WARP_ONLY_CASES window-event-recovery-refreshes-placement window-event-retry-deadline-survives-render-wakes
                    window-event-disable-unhook-honors-retry-deadline
                    out-of-memory-backoff idle-ignores-unrelated-foreground wait-accounting
    NO_GPU_CASES create-validation window-event-lifecycle)

# R-S02-1: repeated device removal at four points (idle, frames in flight, surface change, during stop) with
# leak and hang bounds. Each cycle is a fresh overlay; the per-case timeout (120 s) is the registration default.
motchi_add_gpu_test(integration_device_removal_stress
    SOURCES test_device_removal_stress.cpp
    LIBS motchi_runtime_overlay
    CASES device-removal-stress
    NO_GPU_CASES process-sampler-fail-closed)
