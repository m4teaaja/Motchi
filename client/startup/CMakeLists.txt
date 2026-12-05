# Standalone development and QA startup surface. No network or launch implementation lives here.
set(MOTCHI_GO_EXECUTABLE "" CACHE FILEPATH "Pinned Go 1.27.4 executable used for the Windows helper")
if(NOT MOTCHI_GO_EXECUTABLE)
    set(_motchi_go_candidate "${PROJECT_SOURCE_DIR}/out/tools/go-extract/go/bin/go.exe")
    if(EXISTS "${_motchi_go_candidate}")
        set(MOTCHI_GO_EXECUTABLE "${_motchi_go_candidate}" CACHE FILEPATH "Pinned Go executable" FORCE)
    else()
        find_program(_motchi_go_on_path NAMES go.exe go NO_CACHE)
        set(MOTCHI_GO_EXECUTABLE "${_motchi_go_on_path}")
    endif()
endif()
if(NOT MOTCHI_GO_EXECUTABLE)
    message(FATAL_ERROR "The standalone helper requires the pinned Go 1.27.4 executable")
endif()

set(MOTCHI_ENROLLMENT_MANIFEST_SHA256 "" CACHE STRING
    "Independently enrolled QA manifest SHA-256; empty disables network authentication")
if(MOTCHI_ENROLLMENT_MANIFEST_SHA256)
    string(LENGTH "${MOTCHI_ENROLLMENT_MANIFEST_SHA256}" _motchi_manifest_digest_length)
    if(NOT _motchi_manifest_digest_length EQUAL 64 OR NOT MOTCHI_ENROLLMENT_MANIFEST_SHA256 MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "MOTCHI_ENROLLMENT_MANIFEST_SHA256 must be lowercase SHA-256")
    endif()
endif()
set(_motchi_helper_output "${MOTCHI_SHIP_DIR}/bin/motchi_provisioner.exe")
set(_motchi_helper_identity "${CMAKE_BINARY_DIR}/generated/motchi_helper_identity.h")
file(GLOB_RECURSE _motchi_provisioner_sources CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/client/provisioner/*.go"
    "${PROJECT_SOURCE_DIR}/release/policy/*.go")
add_custom_command(
    OUTPUT "${_motchi_helper_output}" "${_motchi_helper_identity}"
    COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass
        -File "${PROJECT_SOURCE_DIR}/build/ci/foundation/build-standalone-helper.ps1"
        -RepositoryRoot "${PROJECT_SOURCE_DIR}"
        -GoExecutable "${MOTCHI_GO_EXECUTABLE}"
        -OutputExecutable "${_motchi_helper_output}"
        -IdentityHeader "${_motchi_helper_identity}"
        -EnrollmentManifestSHA256 "${MOTCHI_ENROLLMENT_MANIFEST_SHA256}"
    DEPENDS
        ${_motchi_provisioner_sources}
        "${PROJECT_SOURCE_DIR}/go.mod"
        "${PROJECT_SOURCE_DIR}/go.sum"
        "${PROJECT_SOURCE_DIR}/build/toolchains/toolchain-lock.json"
        "${PROJECT_SOURCE_DIR}/build/ci/foundation/build-standalone-helper.ps1"
    VERBATIM
)
add_custom_target(motchi_provisioner DEPENDS "${_motchi_helper_identity}")

motchi_add_shipping_library(motchi_startup_shell STATIC
    SOURCES
        src/pipe_v2_reader.cpp
        src/startup_controller.cpp
        src/startup_window.cpp
        launch/image_pin_windows.cpp
        launch/runtime_process_windows.cpp
        launch/runtime_retirement_windows.cpp
        launch/helper_process_windows.cpp
        launch/standalone_adapter_windows.cpp
)
target_include_directories(motchi_startup_shell PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(motchi_startup_shell PRIVATE "${CMAKE_BINARY_DIR}/generated")
add_dependencies(motchi_startup_shell motchi_provisioner)
target_link_libraries(motchi_startup_shell PUBLIC motchi_contract_startup motchi_platform_windows)
target_compile_definitions(motchi_startup_shell PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(motchi_startup_shell PUBLIC comctl32 user32 gdi32 PRIVATE advapi32 bcrypt shell32 ole32)

add_executable(motchi_standalone_startup WIN32 src/startup_main.cpp)
target_link_libraries(motchi_standalone_startup PRIVATE motchi_hardening motchi_startup_shell
    shell32 ole32 bcrypt)
set_target_properties(motchi_standalone_startup PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_SHIP_DIR}/bin"
    PDB_OUTPUT_DIRECTORY "${MOTCHI_SYMBOL_DIR}")
