# Contract test graph (Q01). Test-only: outputs go to <build>/test and nothing here is packaged.

set(MOTCHI_RUNTIME_FIXTURES "${CMAKE_SOURCE_DIR}/contracts/runtime/fixtures")
set(MOTCHI_PIPE_FIXTURES "${CMAKE_SOURCE_DIR}/contracts/startup/fixtures/pipe-v1")

# Runtime V1: the same assertions compiled as C11 and as C++20.
motchi_add_test_executable(contract_runtime_c11
    SOURCES runtime/runtime_contract_c.c
    LIBS motchi_contract_runtime)
motchi_add_test_executable(contract_runtime_cxx20
    SOURCES runtime/runtime_contract_cpp.cpp
    LIBS motchi_contract_runtime)
motchi_add_test_executable(contract_runtime_layout_c11
    SOURCES runtime/layout_dump_c.c
    LIBS motchi_contract_runtime
    ARGS "${MOTCHI_RUNTIME_FIXTURES}/layout-v1.0.txt" "${MOTCHI_RUNTIME_FIXTURES}/status-v1.0.txt")
motchi_add_test_executable(contract_runtime_layout_cxx20
    SOURCES runtime/layout_dump_cpp.cpp
    LIBS motchi_contract_runtime
    ARGS "${MOTCHI_RUNTIME_FIXTURES}/layout-v1.0.txt" "${MOTCHI_RUNTIME_FIXTURES}/status-v1.0.txt")

# Startup headers compile as C11 and C++20.
motchi_add_test_executable(contract_startup_headers_c11
    SOURCES startup/headers_c.c
    LIBS motchi_contract_startup)
motchi_add_test_executable(contract_startup_headers_cxx20
    SOURCES startup/headers_cpp.cpp
    LIBS motchi_contract_startup)

# Startup pipe binding: C++ reference codec against the Go-generated golden corpus.
motchi_add_test_executable(contract_startup_pipe_golden
    SOURCES startup/pipe_v1_reference.cpp startup/pipe_v1_golden_test.cpp
    LIBS motchi_contract_startup
    ARGS "${MOTCHI_PIPE_FIXTURES}")

# Startup Pipe V2: independently decode provider bytes using the public C bindings.
set(MOTCHI_PIPE_V2_FIXTURES "${CMAKE_SOURCE_DIR}/contracts/startup/fixtures/pipe-v2")
motchi_add_test_executable(contract_startup_pipe_v2_consumer
    SOURCES startup/pipe_v2_consumer_golden.cpp
    LIBS motchi_contract_startup
    ARGS "${MOTCHI_PIPE_V2_FIXTURES}/consumer-session.bin"
         "${MOTCHI_PIPE_V2_FIXTURES}/consumer-mixed-major.bin")

# Shared primitives frozen for P1 (portable core everywhere, Windows platform on MSVC).
motchi_add_test_executable(contract_runtime_core
    SOURCES foundation/core_tests.cpp
    LIBS motchi_runtime_core)
if(MSVC)
    motchi_add_test_executable(contract_platform_windows
        SOURCES foundation/platform_tests.cpp
        LIBS motchi_platform_windows motchi_runtime_core)

    # PE hardening evidence for every linked contract test image (static CRT, ASLR, DEP, CFG, CET).
    find_program(MOTCHI_POWERSHELL NAMES pwsh powershell REQUIRED)
    add_test(NAME foundation_pe_hardening
        COMMAND "${MOTCHI_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/build/ci/foundation/check-pe-hardening.ps1"
                -Directory "${MOTCHI_TEST_DIR}/bin")
    set_tests_properties(foundation_pe_hardening PROPERTIES TIMEOUT 120 LABELS "foundation")

    # The images that would ship are scanned directly. Without this, a shipped image is only covered
    # when some test target happens to copy it into the test directory.
    add_test(NAME foundation_pe_hardening_ship
        COMMAND "${MOTCHI_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/build/ci/foundation/check-pe-hardening.ps1"
                -Directory "${MOTCHI_SHIP_DIR}/bin"
                -Require "motchi_standalone.exe,motchi_standalone_startup.exe,motchi_provisioner.exe")
    set_tests_properties(foundation_pe_hardening_ship PROPERTIES TIMEOUT 120 LABELS "foundation")

    add_test(NAME foundation_ship_has_no_symbols
        COMMAND "${CMAKE_COMMAND}" "-DDIR=${MOTCHI_SHIP_DIR}"
                "-DINVENTORY=${CMAKE_SOURCE_DIR}/release/packaging/windows-msvc-release-ship-inventory.txt"
                -P "${CMAKE_SOURCE_DIR}/build/ci/foundation/check-no-symbols.cmake")
    set_tests_properties(foundation_ship_has_no_symbols PROPERTIES TIMEOUT 60 LABELS "foundation")

    # Deliberately unhardened fixture image (no CFG, no CET, dynamic CRT) in its own directory. The check
    # must reject it and name each missing property; an unrelated failure does not satisfy the regex.
    add_executable(contract_pe_rejected_fixture startup/headers_c.c)
    target_compile_definitions(contract_pe_rejected_fixture PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(contract_pe_rejected_fixture PRIVATE motchi_contract_startup)
    set_target_properties(contract_pe_rejected_fixture PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/rejected-fixture")
    target_link_options(contract_pe_rejected_fixture PRIVATE /GUARD:NO /CETCOMPAT:NO)
    add_test(NAME foundation_pe_hardening_rejects_fixture
        COMMAND "${MOTCHI_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/build/ci/foundation/check-pe-hardening.ps1"
                -Directory "${MOTCHI_TEST_DIR}/rejected-fixture")
    set_tests_properties(foundation_pe_hardening_rejects_fixture PROPERTIES TIMEOUT 120 LABELS "foundation"
        PASS_REGULAR_EXPRESSION "FAIL contract_pe_rejected_fixture\\.exe: missing Control Flow Guard; CET shadow stack compat; static CRT \\(imports [^)]*(VCRUNTIME|ucrtbase|api-ms-win-crt)")
endif()
