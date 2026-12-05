cmake_minimum_required(VERSION 3.25)

# Motchi native build root (FND-02). Use the presets in CMakePresets.json; every build tree lives under
# the ignored out/ directory.
#
# Build-graph boundaries (enforced by build/ci/foundation/policy.json and the cmake-graph check):
#   shipping   contracts/, client/platform/windows, client/runtime/*, later client/host/*, client/startup
#   tests      tests/** only; nothing outside tests/ may link a test target or a fixture
# The standalone shell (client/startup), runtime executable (client/host/standalone), Go helper
# (client/provisioner) and Go service (service/) are separate graphs. The runtime never links the shell or
# the host, and the shell never links the runtime.

project(motchi LANGUAGES C CXX)

option(MOTCHI_CONTRACT_ONLY "Build only the portable contract and core targets (non-Windows lanes)" OFF)
option(MOTCHI_BUILD_TESTS "Build the isolated test graph under tests/" ON)
set(MOTCHI_TOOLCHAIN_POLICY "STRICT" CACHE STRING "Toolchain lock policy: STRICT or REPORT")
set_property(CACHE MOTCHI_TOOLCHAIN_POLICY PROPERTY STRINGS STRICT REPORT)

if(NOT MOTCHI_TOOLCHAIN_POLICY MATCHES "^(STRICT|REPORT)$")
    message(FATAL_ERROR "MOTCHI_TOOLCHAIN_POLICY must be STRICT or REPORT")
endif()
if(NOT MSVC AND NOT MOTCHI_CONTRACT_ONLY)
    message(FATAL_ERROR "The Motchi native client is built with MSVC. Non-MSVC lanes set MOTCHI_CONTRACT_ONLY=ON.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Motchi targets 64-bit platforms only")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT: no redistributable runtime on the target machine.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/build/toolchains/cmake")
include(MotchiToolchain)
include(MotchiHardening)
include(MotchiTargets)

# Request the CMake file-API code model so build/ci/foundation can check the real target graph. CMake
# reads queries before configuring, so this takes effect from the second configure; CI creates the query
# file before its first configure.
file(WRITE "${CMAKE_BINARY_DIR}/.cmake/api/v1/query/codemodel-v2" "")

enable_testing()

# --- Shipping graph -------------------------------------------------------------------------------
add_subdirectory(contracts/runtime)
add_subdirectory(contracts/startup)
add_subdirectory(client/runtime/core)
if(MSVC)
    add_subdirectory(client/platform/windows)
    # S03 (MOD-01/MOD-02). Portable code, built on the Windows lane only until a Linux lane verifies it.
    add_subdirectory(client/runtime/model)
    add_subdirectory(client/runtime/config)
    # S02 (GFX-01/GFX-02). D3D12/DirectComposition renderer and the instance-owned overlay.
    add_subdirectory(client/runtime/gfx)
    add_subdirectory(client/runtime/overlay)
    add_subdirectory(client/runtime/ui)
    add_subdirectory(client/runtime/clickgui)
    # S08 (UX-01/UX-02) and S06 (PRV-02): standalone startup controller and restricted host adapter.
    add_subdirectory(client/startup)
    add_subdirectory(client/host/common)
    add_subdirectory(client/host/standalone)
endif()

# --- Test graph (isolated output directory, never packaged) ----------------------------------------
if(MOTCHI_BUILD_TESTS)
    add_subdirectory(tests/contract)
    if(MSVC)
        add_subdirectory(tests/unit/model)
        add_subdirectory(tests/unit/config)
        add_subdirectory(tests/integration/config)
        # S02 (GFX-01/GFX-02).
        add_subdirectory(tests/unit/gfx)
        add_subdirectory(tests/integration/gfx)
        add_subdirectory(tests/visual/gfx)
        add_subdirectory(tests/unit/ui)
        add_subdirectory(tests/visual/clickgui)
        # Startup UI/controller tests remain isolated from shipping targets.
        add_subdirectory(tests/unit/startup)
        add_subdirectory(tests/visual/startup)
        add_subdirectory(tests/integration/host)
        add_subdirectory(tests/visual/host)
        add_subdirectory(tests/unit/host_input)
        add_subdirectory(tests/unit/host_gate)
    endif()
endif()
