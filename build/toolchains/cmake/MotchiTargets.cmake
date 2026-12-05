# Target helpers that keep the shipping and test graphs apart.
#
# Shipping targets build into <build>/ship/, test targets into <build>/test/. Test targets may link
# shipping libraries; the reverse is rejected by build/ci/foundation (cmake-graph check).

set(MOTCHI_SHIP_DIR "${CMAKE_BINARY_DIR}/ship")
set(MOTCHI_TEST_DIR "${CMAKE_BINARY_DIR}/test")
# Linker PDBs of shipped images stay outside the distribution tree (ADR-005, 2026-12-05).
set(MOTCHI_SYMBOL_DIR "${CMAKE_BINARY_DIR}/symbols")

function(_motchi_guard_shipping_dir)
    file(RELATIVE_PATH _rel "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
    if(_rel MATCHES "^tests(/|$)" OR _rel MATCHES "(^|/)(fixtures|testdata|mocks|fakes)(/|$)")
        message(FATAL_ERROR "Shipping target declared in test/fixture directory '${_rel}'")
    endif()
endfunction()

function(_motchi_guard_test_dir)
    file(RELATIVE_PATH _rel "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT _rel MATCHES "^tests(/|$)")
        message(FATAL_ERROR "Test target declared outside tests/: '${_rel}'")
    endif()
endfunction()

# motchi_add_shipping_library(<name> <STATIC|INTERFACE> [SOURCES ...])
function(motchi_add_shipping_library name kind)
    cmake_parse_arguments(ARG "" "" "SOURCES" ${ARGN})
    _motchi_guard_shipping_dir()
    if(kind STREQUAL "INTERFACE")
        add_library(${name} INTERFACE)
    elseif(kind STREQUAL "STATIC")
        add_library(${name} STATIC ${ARG_SOURCES})
        target_link_libraries(${name} PRIVATE motchi_hardening)
        set_target_properties(${name} PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${MOTCHI_SHIP_DIR}/lib")
    else()
        message(FATAL_ERROR "motchi_add_shipping_library: unsupported kind ${kind}")
    endif()
endfunction()

# motchi_add_test_executable(<name> SOURCES ... [LIBS ...] [ARGS ...] [NO_TEST])
function(motchi_add_test_executable name)
    cmake_parse_arguments(ARG "NO_TEST" "" "SOURCES;LIBS;ARGS" ${ARGN})
    _motchi_guard_test_dir()
    add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE motchi_hardening ${ARG_LIBS})
    if(MSVC)
        # Test programs use the portable C library (fopen, getenv); product code does not get this.
        target_compile_definitions(${name} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/bin")
    if(NOT ARG_NO_TEST)
        add_test(NAME ${name} COMMAND ${name} ${ARG_ARGS})
        set_tests_properties(${name} PROPERTIES TIMEOUT 60 LABELS "contract")
    endif()
endfunction()
