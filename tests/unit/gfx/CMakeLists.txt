# Unit tests for client/runtime/{core log/thread, gfx, overlay} (S02, GFX-01/02). Test-only: outputs go to
# <build>/test and nothing here is packaged. No test in this directory needs a GPU or a desktop window.
function(motchi_add_gfx_unit_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;LABELS" ${ARGN})
    motchi_add_test_executable(${name} SOURCES ${ARG_SOURCES} LIBS ${ARG_LIBS})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(${name} PROPERTIES LABELS "unit;gfx;${ARG_LABELS}")
endfunction()

motchi_add_gfx_unit_test(unit_core_log SOURCES test_core_log.cpp LIBS motchi_runtime_core)
motchi_add_gfx_unit_test(unit_core_thread SOURCES test_core_thread.cpp LIBS motchi_runtime_core)
