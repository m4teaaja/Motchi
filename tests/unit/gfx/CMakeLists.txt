# Unit tests for client/runtime/{core log/thread, gfx, overlay} (S02, GFX-01/02). Test-only: outputs go to
# <build>/test and nothing here is packaged. No test in this directory needs a GPU adapter or a desktop window.
function(motchi_add_gfx_unit_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;LABELS" ${ARGN})
    motchi_add_test_executable(${name} SOURCES ${ARG_SOURCES} LIBS ${ARG_LIBS})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(${name} PROPERTIES LABELS "unit;gfx;${ARG_LABELS}")
endfunction()

motchi_add_gfx_unit_test(unit_core_log SOURCES test_core_log.cpp LIBS motchi_runtime_core)
motchi_add_gfx_unit_test(unit_core_thread SOURCES test_core_thread.cpp LIBS motchi_runtime_core)
motchi_add_gfx_unit_test(unit_gfx_draw_list SOURCES test_draw_list.cpp LIBS motchi_runtime_gfx)
motchi_add_gfx_unit_test(unit_gfx_text_system SOURCES test_text_system.cpp LIBS motchi_runtime_gfx)
motchi_add_gfx_unit_test(unit_overlay_scheduling SOURCES test_scheduling.cpp LIBS motchi_runtime_overlay)
motchi_add_gfx_unit_test(unit_overlay_surface_seam SOURCES test_surface_seam.cpp LIBS motchi_runtime_overlay)

# Shader layout: the same HLSL compiled by the locked FXC with reflection kept (test-only variant).
include("${CMAKE_SOURCE_DIR}/client/runtime/gfx/cmake/MotchiShaders.cmake")
get_target_property(_motchi_hlsl motchi_runtime_gfx MOTCHI_GFX_HLSL)
set(_cso_dir "${CMAKE_CURRENT_BINARY_DIR}/reflect")
foreach(stage VS PS)
    string(TOLOWER "${stage}" _s)
    set(_cso "${_cso_dir}/ui_${_s}.cso")
    add_custom_command(OUTPUT "${_cso}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_cso_dir}"
        COMMAND "${MOTCHI_FXC}" /nologo /O3 /WX /T ${_s}_5_1 /E ${stage}Main /Fo "${_cso}" "${_motchi_hlsl}"
        DEPENDS "${_motchi_hlsl}" VERBATIM COMMENT "Compiling ui.hlsl ${stage}Main with reflection (test)")
    list(APPEND _motchi_cso "${_cso}")
endforeach()
motchi_add_gfx_unit_test(unit_gfx_shader_layout SOURCES test_shader_layout.cpp ${_motchi_cso}
    LIBS motchi_runtime_gfx d3dcompiler)
target_compile_definitions(unit_gfx_shader_layout PRIVATE
    MOTCHI_UI_VS_CSO="${_cso_dir}/ui_vs.cso" MOTCHI_UI_PS_CSO="${_cso_dir}/ui_ps.cso")

# Pinned thread, including a test-only DLL that must stay loaded while its thread runs.
add_library(test_gfx_pinned_module SHARED pinned_module_dll.cpp)
target_link_libraries(test_gfx_pinned_module PRIVATE motchi_hardening motchi_runtime_overlay)
motchi_harden_dll(test_gfx_pinned_module)
set_target_properties(test_gfx_pinned_module PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/lib"
    LIBRARY_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/bin")
motchi_add_gfx_unit_test(unit_overlay_pinned_thread SOURCES test_pinned_thread.cpp LIBS motchi_runtime_overlay)
add_dependencies(unit_overlay_pinned_thread test_gfx_pinned_module)
