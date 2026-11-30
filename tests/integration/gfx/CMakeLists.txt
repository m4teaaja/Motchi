# GPU/desktop integration tests for client/runtime/{gfx,overlay} (S02, GFX-01/02, Q04/Q15). Test-only.
#
# Every scenario is registered once per adapter lane:
#   gpu-warp  WARP (Microsoft Basic Render Driver): meaningful on hosted runners without a GPU; needs a
#             desktop session with DWM (label "desktop").
#   gpu-hw    the hardware adapter that drives the target window's monitor. A run without one reports
#             BLOCKED (exit code 3) and therefore fails: CI must exclude this label explicitly (see the S02
#             handoff for the proposed test-preset filter) instead of letting it skip silently.
# motchi_add_gpu_test(<exe> SOURCES ... LIBS ... CASES ... [WARP_ONLY_CASES ...] [HW_ONLY_CASES ...]
#                     [NO_GPU_CASES ...])
# Evidence records are written to <build>/test/evidence/gfx; expected records come from tests/visual/gfx/expected.
# HW_ONLY_CASES register in the gpu-hw lane with an extra "interactive" label: they need a real interactive
# desktop (foreground activation), so they are excluded from hosted CI together with gpu-hw and run by the lead.
function(motchi_add_gpu_test exe)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;CASES;WARP_ONLY_CASES;HW_ONLY_CASES;NO_GPU_CASES" ${ARGN})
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
            set_tests_properties(${_name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
                                 LABELS "integration;gfx;desktop;gpu-${lane}")
        endforeach()
    endforeach()
    foreach(c ${ARG_NO_GPU_CASES})
        set(_name "${exe}.${c}")
        add_test(NAME ${_name} COMMAND ${exe} --case ${c})
        set_tests_properties(${_name} PROPERTIES TIMEOUT 60 LABELS "integration;gfx;desktop")
    endforeach()
    # Interactive-only cases: real foreground activation is required, so they run on the hardware adapter in
    # the lead's interactive session and carry the gpu-hw label that hosted CI already excludes.
    foreach(c ${ARG_HW_ONLY_CASES})
        set(_name "${exe}.hw.${c}")
        add_test(NAME ${_name} COMMAND ${exe} --adapter hardware --case ${c}
                 --out "${MOTCHI_GFX_EVIDENCE_DIR_NATIVE}" --expect "${MOTCHI_GFX_EXPECT_DIR_NATIVE}")
        set_tests_properties(${_name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
                             LABELS "integration;gfx;desktop;gpu-hw;interactive")
    endforeach()
endfunction()

motchi_add_gpu_test(integration_gfx_renderer
    SOURCES test_gfx_renderer.cpp
    LIBS motchi_runtime_overlay
    CASES adapter-on-target-monitor one-batch-timestamps-no-waits-no-allocations dirty-atlas-rows
          busy-slots-under-gpu-stall resize-after-idle device-removal)

option(MOTCHI_TEST_S02_OLD_HOOK "Register the interactive control on a copy with the historical production hook restored" OFF)
set(s02_foreground_cases idle-ignores-unrelated-foreground)
if(MOTCHI_TEST_S02_OLD_HOOK)
    list(APPEND s02_foreground_cases old-hook-mutation-wakes-idle)
endif()

motchi_add_gpu_test(integration_overlay
    SOURCES test_overlay.cpp
    LIBS motchi_runtime_overlay
    CASES ready window-identity main-window-selection external-wm-close coalescing-and-idle
          idle-message-wakeup-counted-separately
          frame-rate-limit-and-animation no-allocations-after-warmup focus minimize-restore maximize-resize
          dpi-change framebuffer-tolerance surface-release-recreate device-removed-while-rendering
          device-removed-while-idle busy-fence-timeout resize-while-gpu-busy bounded-device-recovery failed-submit-signal
          target-destroyed-before-stop stop-sequence stop-quarantine stop-before-ready restart-cycles
          mutation-hook-detach-cleans-dequeued-install
          input-queue-attachment-observation
    WARP_ONLY_CASES out-of-memory-backoff
    HW_ONLY_CASES ${s02_foreground_cases}
    NO_GPU_CASES create-validation overlay-window-partial-registration-cleared)

# Uses synthetic wait return values and needs neither a window nor a GPU.
add_test(NAME integration_overlay.wait-accounting COMMAND integration_overlay --case wait-accounting)
set_tests_properties(integration_overlay.wait-accounting PROPERTIES TIMEOUT 10 LABELS "integration;gfx")
