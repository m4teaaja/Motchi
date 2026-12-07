cmake_minimum_required(VERSION 3.25)
project(MotchiNativeQaHelper LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The native QA helper requires Windows x64 MSVC")
endif()

if(DEFINED MOTCHI_SODIUM_INCLUDE OR DEFINED MOTCHI_SODIUM_LIBRARY)
    message(FATAL_ERROR "libsodium headers and library are derived from the pinned archive; path overrides are not supported")
endif()
if(NOT DEFINED MOTCHI_SODIUM_ARCHIVE OR NOT EXISTS "${MOTCHI_SODIUM_ARCHIVE}")
    message(FATAL_ERROR "Pass the upstream libsodium MSVC archive; its headers and library are derived and verified")
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" sodium_lock)
string(JSON expected_sodium_source_digest GET "${sodium_lock}" libsodium archive_sha256)
string(JSON expected_sodium_library_digest GET "${sodium_lock}" libsodium static_library_sha256)
file(SHA256 "${MOTCHI_SODIUM_ARCHIVE}" actual_sodium_source_digest)
if(NOT actual_sodium_source_digest STREQUAL expected_sodium_source_digest)
    message(FATAL_ERROR "libsodium archive does not match the tracked source pin")
endif()

function(motchi_validate_no_reparse_components path)
    cmake_path(ABSOLUTE_PATH path NORMALIZE OUTPUT_VARIABLE current)
    while(TRUE)
        if(IS_SYMLINK "${current}")
            message(FATAL_ERROR "Refusing path containing a symlink or reparse-point component: ${current}")
        endif()
        cmake_path(GET current PARENT_PATH parent)
        if(parent STREQUAL current OR parent STREQUAL "")
            break()
        endif()
        set(current "${parent}")
    endwhile()
endfunction()

function(motchi_prepare_owned_extraction destination marker_name marker_value)
    cmake_path(ABSOLUTE_PATH destination NORMALIZE OUTPUT_VARIABLE destination_normalized)
    cmake_path(ABSOLUTE_PATH CMAKE_BINARY_DIR NORMALIZE OUTPUT_VARIABLE build_normalized)
    cmake_path(IS_PREFIX build_normalized "${destination_normalized}" NORMALIZE destination_is_build_descendant)
    if(NOT destination_is_build_descendant OR destination_normalized STREQUAL build_normalized)
        message(FATAL_ERROR "Pinned dependency extraction path is not a strict build-directory descendant")
    endif()
    motchi_validate_no_reparse_components("${destination_normalized}")
    if(EXISTS "${destination}" OR IS_SYMLINK "${destination}")
        set(marker "${destination}/${marker_name}")
        motchi_validate_no_reparse_components("${destination_normalized}")
        if(IS_SYMLINK "${marker}")
            message(FATAL_ERROR "Refusing to use dependency ownership marker through a reparse point")
        endif()
        if(NOT EXISTS "${marker}")
            message(FATAL_ERROR "Refusing to remove dependency source directory without Motchi ownership marker")
        endif()
        file(READ "${marker}" existing_marker_value)
        if(NOT existing_marker_value STREQUAL marker_value)
            message(FATAL_ERROR "Refusing to remove dependency source directory with unexpected ownership marker")
        endif()
    endif()
    file(REMOVE_RECURSE "${destination}")
    if(EXISTS "${destination}" OR IS_SYMLINK "${destination}")
        # Windows can leave a partially deleted tree when a file is locked.
        # Restore the proof of ownership before returning the cleanup failure.
        motchi_validate_no_reparse_components("${destination_normalized}")
        set(marker "${destination}/${marker_name}")
        if(IS_SYMLINK "${marker}")
            message(FATAL_ERROR "Failed to remove old dependency source directory; ownership marker became a reparse point")
        endif()
        if(NOT EXISTS "${marker}")
            file(WRITE "${marker}" "${marker_value}")
        else()
            file(READ "${marker}" restored_marker_value)
            if(NOT restored_marker_value STREQUAL marker_value)
                message(FATAL_ERROR "Failed to remove old dependency source directory; ownership marker changed")
            endif()
        endif()
        message(FATAL_ERROR "Failed to remove old dependency source directory; refusing extraction")
    endif()
    file(MAKE_DIRECTORY "${destination}")
    motchi_validate_no_reparse_components("${destination}")
    file(WRITE "${destination}/${marker_name}" "${marker_value}")
endfunction()

function(motchi_extract_prepared_archive archive destination marker_name marker_value)
    motchi_validate_no_reparse_components("${destination}")
    set(worker "${CMAKE_CURRENT_LIST_DIR}/archive-extract-worker.cmake")
    motchi_validate_no_reparse_components("${worker}")
    if(NOT EXISTS "${worker}" OR IS_SYMLINK "${worker}")
        message(FATAL_ERROR "Tracked archive extraction worker is missing or unsafe")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}"
        "-DMOTCHI_EXTRACT_ARCHIVE=${archive}"
        "-DMOTCHI_EXTRACT_DESTINATION=${destination}"
        -P "${worker}"
        RESULT_VARIABLE extract_result OUTPUT_VARIABLE extract_stdout ERROR_VARIABLE extract_stderr)
    if(NOT extract_result EQUAL 0)
        set(MOTCHI_EXTRACT_RESULT "${extract_result}" PARENT_SCOPE)
        set(MOTCHI_EXTRACT_ERROR "${extract_stdout}${extract_stderr}" PARENT_SCOPE)
    else()
        set(MOTCHI_EXTRACT_RESULT 0 PARENT_SCOPE)
        set(MOTCHI_EXTRACT_ERROR "" PARENT_SCOPE)
    endif()
endfunction()
set(sodium_extract "${CMAKE_BINARY_DIR}/verified-libsodium")
motchi_prepare_owned_extraction("${sodium_extract}"
    ".motchi-native-qa-owned-dependency" "Motchi native QA pinned libsodium source directory v1\n")
motchi_extract_prepared_archive("${MOTCHI_SODIUM_ARCHIVE}" "${sodium_extract}"
    ".motchi-native-qa-owned-dependency" "Motchi native QA pinned libsodium source directory v1\n")
if(NOT MOTCHI_EXTRACT_RESULT EQUAL 0)
    message(FATAL_ERROR "Pinned libsodium archive extraction failed: ${MOTCHI_EXTRACT_ERROR}")
endif()
set(sodium_root "${sodium_extract}/libsodium")
set(MOTCHI_SODIUM_INCLUDE "${sodium_root}/include")
set(MOTCHI_SODIUM_LIBRARY "${sodium_root}/x64/Release/v143/static/libsodium.lib")
if(NOT EXISTS "${MOTCHI_SODIUM_INCLUDE}/sodium.h" OR NOT EXISTS "${MOTCHI_SODIUM_LIBRARY}")
    message(FATAL_ERROR "Pinned libsodium archive lacks the expected headers or static library")
endif()
file(SHA256 "${MOTCHI_SODIUM_LIBRARY}" actual_sodium_digest)
if(NOT actual_sodium_digest STREQUAL expected_sodium_library_digest)
    message(FATAL_ERROR "libsodium library does not match the tracked static-library pin")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../../build/toolchains/cmake/MotchiHardening.cmake")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" dependency_lock)
string(JSON nlohmann_url GET "${dependency_lock}" nlohmann_json archive)
string(JSON nlohmann_archive_hash GET "${dependency_lock}" nlohmann_json archive_sha256)
set(nlohmann_root "${CMAKE_BINARY_DIR}/verified-nlohmann-json")
set(nlohmann_archive_owned FALSE)
if(DEFINED MOTCHI_NLOHMANN_ARCHIVE AND NOT "${MOTCHI_NLOHMANN_ARCHIVE}" STREQUAL "")
    set(nlohmann_archive "${MOTCHI_NLOHMANN_ARCHIVE}")
    if(NOT EXISTS "${nlohmann_archive}")
        message(FATAL_ERROR "MOTCHI_NLOHMANN_ARCHIVE does not exist")
    endif()
    file(SHA256 "${nlohmann_archive}" nlohmann_actual_hash)
    if(NOT nlohmann_actual_hash STREQUAL nlohmann_archive_hash)
        message(FATAL_ERROR "nlohmann archive does not match the tracked source pin")
    endif()
    motchi_prepare_owned_extraction("${nlohmann_root}"
        ".motchi-native-qa-owned-dependency" "Motchi native QA pinned nlohmann source directory v1\n")
else()
    set(nlohmann_archive_owned TRUE)
    # Validate ownership, path safety, and removability before an internal
    # download can create an owned archive that a fatal precondition strands.
    motchi_prepare_owned_extraction("${nlohmann_root}"
        ".motchi-native-qa-owned-dependency" "Motchi native QA pinned nlohmann source directory v1\n")
    motchi_validate_no_reparse_components("${CMAKE_BINARY_DIR}")
    string(RANDOM LENGTH 32 ALPHABET 0123456789abcdef nlohmann_stage_id)
    set(nlohmann_archive "${CMAKE_BINARY_DIR}/.motchi-nlohmann-${nlohmann_stage_id}.part")
    if(EXISTS "${nlohmann_archive}" OR IS_SYMLINK "${nlohmann_archive}")
        message(FATAL_ERROR "Generated nlohmann staging path already exists")
    endif()
    file(DOWNLOAD "${nlohmann_url}" "${nlohmann_archive}"
        TIMEOUT 60 INACTIVITY_TIMEOUT 20 STATUS nlohmann_download_status)
    list(GET nlohmann_download_status 0 nlohmann_download_code)
    if(NOT nlohmann_download_code EQUAL 0)
        file(REMOVE "${nlohmann_archive}")
        if(EXISTS "${nlohmann_archive}" OR IS_SYMLINK "${nlohmann_archive}")
            message(FATAL_ERROR "Unable to remove failed nlohmann staging archive")
        endif()
        list(GET nlohmann_download_status 1 nlohmann_download_message)
        message(FATAL_ERROR "Pinned nlohmann archive download failed: ${nlohmann_download_message}")
    endif()
endif()
file(SHA256 "${nlohmann_archive}" nlohmann_actual_hash)
if(NOT nlohmann_actual_hash STREQUAL nlohmann_archive_hash)
    if(nlohmann_archive_owned)
        file(REMOVE "${nlohmann_archive}")
        if(EXISTS "${nlohmann_archive}" OR IS_SYMLINK "${nlohmann_archive}")
            message(FATAL_ERROR "Unable to remove mismatched nlohmann staging archive")
        endif()
    endif()
    message(FATAL_ERROR "nlohmann archive does not match the tracked source pin")
endif()

# Never reuse an extracted source tree: reconfigure starts from verified archive bytes.
motchi_extract_prepared_archive("${nlohmann_archive}" "${nlohmann_root}"
    ".motchi-native-qa-owned-dependency" "Motchi native QA pinned nlohmann source directory v1\n")
if(NOT MOTCHI_EXTRACT_RESULT EQUAL 0)
    if(nlohmann_archive_owned)
        file(REMOVE "${nlohmann_archive}")
        if(EXISTS "${nlohmann_archive}" OR IS_SYMLINK "${nlohmann_archive}")
            message(FATAL_ERROR "Unable to remove staging archive after extraction failure")
        endif()
    endif()
    message(FATAL_ERROR "Pinned nlohmann archive extraction failed; marked extraction directory can be safely cleaned on reconfigure: ${MOTCHI_EXTRACT_ERROR}")
endif()
if(nlohmann_archive_owned)
    file(REMOVE "${nlohmann_archive}")
    if(EXISTS "${nlohmann_archive}" OR IS_SYMLINK "${nlohmann_archive}")
        message(FATAL_ERROR "Unable to remove extracted nlohmann staging archive")
    endif()
endif()
set(nlohmann_include "${nlohmann_root}/json/include")
if(NOT EXISTS "${nlohmann_include}/nlohmann/json.hpp")
    message(FATAL_ERROR "Pinned nlohmann archive lacks the expected header")
endif()
add_library(motchi_pinned_nlohmann INTERFACE)
target_include_directories(motchi_pinned_nlohmann SYSTEM INTERFACE "${nlohmann_include}")
add_library(nlohmann_json::nlohmann_json ALIAS motchi_pinned_nlohmann)

add_executable(motchi_provisioner
    unenrolled_qa_helper.cpp
    pipe_v2_lifecycle.cpp
    synthetic_verifier.cpp)
target_compile_definitions(motchi_provisioner PRIVATE SODIUM_STATIC)
target_include_directories(motchi_provisioner PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../contracts/startup/include")
target_include_directories(motchi_provisioner SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(motchi_provisioner PRIVATE motchi_hardening nlohmann_json::nlohmann_json
    "${MOTCHI_SODIUM_LIBRARY}" advapi32)

# The scoped test executable is never part of the helper image or shipping graph.
enable_testing()
add_executable(native_credential_store_test credential_store.cpp credential_store_test.cpp)
target_compile_definitions(native_credential_store_test PRIVATE SODIUM_STATIC)
target_include_directories(native_credential_store_test SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(native_credential_store_test PRIVATE motchi_hardening "${MOTCHI_SODIUM_LIBRARY}" advapi32 crypt32)
add_test(NAME native_credential_store_test COMMAND native_credential_store_test "${CMAKE_BINARY_DIR}")
set_tests_properties(native_credential_store_test PROPERTIES TIMEOUT 30)

# Test-only HTTP V2 proof transcript parity. This target composes the frozen
# transcript with the existing QA credential store and is never linked to the
# helper or any shipping target.
add_executable(native_http_v2_proof_qa_test
    credential_store.cpp
    http_v2_proof_qa.cpp
    http_v2_proof_qa_test.cpp)
target_compile_definitions(native_http_v2_proof_qa_test PRIVATE SODIUM_STATIC)
target_include_directories(native_http_v2_proof_qa_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(native_http_v2_proof_qa_test SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_include_directories(native_http_v2_proof_qa_test SYSTEM PRIVATE "${nlohmann_include}")
target_link_libraries(native_http_v2_proof_qa_test PRIVATE motchi_hardening "${MOTCHI_SODIUM_LIBRARY}" advapi32 crypt32)
string(RANDOM LENGTH 24 ALPHABET 0123456789abcdef proof_run_id)
add_test(NAME native_http_v2_proof_qa_test
    COMMAND native_http_v2_proof_qa_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../contracts/http/fixtures/v2/proofs.json"
        "${CMAKE_BINARY_DIR}/httpv2-proof-disposable-${proof_run_id}")
set_tests_properties(native_http_v2_proof_qa_test PROPERTIES TIMEOUT 30)

add_executable(native_handoff_verifier_test
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/security/handoff/native_verifier_test.cpp"
    synthetic_verifier.cpp)
target_compile_definitions(native_handoff_verifier_test PRIVATE SODIUM_STATIC)
target_include_directories(native_handoff_verifier_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../contracts/startup/include")
target_include_directories(native_handoff_verifier_test SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(native_handoff_verifier_test PRIVATE motchi_hardening nlohmann_json::nlohmann_json
    "${MOTCHI_SODIUM_LIBRARY}" advapi32)
add_test(NAME native_handoff_verifier_test COMMAND native_handoff_verifier_test)

# Helper-side Pipe V2 lifecycle component and its injected backend tests.
add_executable(native_pipe_v2_lifecycle_test
    pipe_v2_lifecycle.cpp
    pipe_v2_lifecycle_test.cpp)
target_include_directories(native_pipe_v2_lifecycle_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(native_pipe_v2_lifecycle_test PRIVATE motchi_hardening)
add_test(NAME native_pipe_v2_lifecycle_test COMMAND native_pipe_v2_lifecycle_test)

# Test-only runtime probe: compiler-guarded synthetic indirect calls and
# read-only process/hardware CET capability reporting. Never linked into helper.
add_executable(native_cfg_runtime_probe cfg_runtime_probe.cpp)
target_link_libraries(native_cfg_runtime_probe PRIVATE motchi_hardening)
add_test(NAME native_cfg_runtime_probe COMMAND native_cfg_runtime_probe)
set_tests_properties(native_cfg_runtime_probe PROPERTIES SKIP_RETURN_CODE 77)

# Counterfactuals compile the same component with one invariant bypassed;
# CTest expects each corresponding test executable to reject that behavior.
foreach(mutation IN ITEMS cleanup expiry read_gate)
    add_executable(native_pipe_v2_mutation_${mutation}
        pipe_v2_lifecycle.cpp
        pipe_v2_lifecycle_test.cpp)
    target_include_directories(native_pipe_v2_mutation_${mutation} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(native_pipe_v2_mutation_${mutation} PRIVATE MOTCHI_MUTATE_${mutation}=1)
    target_link_libraries(native_pipe_v2_mutation_${mutation} PRIVATE motchi_hardening)
    if(mutation STREQUAL "read_gate")
        set(mutation_argument "read-gate")
    else()
        set(mutation_argument "${mutation}")
    endif()
    add_test(NAME native_pipe_v2_mutation_${mutation}
        COMMAND native_pipe_v2_mutation_${mutation} --counterfactual-${mutation_argument})
endforeach()
set_tests_properties(native_pipe_v2_mutation_cleanup PROPERTIES
    PASS_REGULAR_EXPRESSION "COUNTERFACTUAL_CONFIRMED: cleanup did not precede CANCELLED state")
set_tests_properties(native_pipe_v2_mutation_expiry PROPERTIES
    PASS_REGULAR_EXPRESSION "COUNTERFACTUAL_CONFIRMED: consume accepted at expiry equality")
set_tests_properties(native_pipe_v2_mutation_read_gate PROPERTIES
    PASS_REGULAR_EXPRESSION "COUNTERFACTUAL_CONFIRMED: payload read occurred after expiry rejection")

# Terminality counterfactual preserves expiry rejection and cleanup, but restores
# the prior active state. Its selected regression tests must report their exact
# assertion markers; an arbitrary nonzero exit is not accepted as evidence.
add_executable(native_pipe_v2_mutation_expiry_terminality
    pipe_v2_lifecycle.cpp
    pipe_v2_lifecycle_test.cpp)
target_include_directories(native_pipe_v2_mutation_expiry_terminality PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(native_pipe_v2_mutation_expiry_terminality PRIVATE MOTCHI_MUTATE_expiry_terminality=1)
target_link_libraries(native_pipe_v2_mutation_expiry_terminality PRIVATE motchi_hardening)
add_test(NAME native_pipe_v2_mutation_expiry_offer_terminality
    COMMAND native_pipe_v2_mutation_expiry_terminality --counterfactual-offer)
set_tests_properties(native_pipe_v2_mutation_expiry_offer_terminality PROPERTIES
    PASS_REGULAR_EXPRESSION "COUNTERFACTUAL_CONFIRMED: REGRESSION: expired offer allowed a second offer in the same generation")
add_test(NAME native_pipe_v2_mutation_expiry_consume_terminality
    COMMAND native_pipe_v2_mutation_expiry_terminality --counterfactual-consume)
set_tests_properties(native_pipe_v2_mutation_expiry_consume_terminality PROPERTIES
    PASS_REGULAR_EXPRESSION "COUNTERFACTUAL_CONFIRMED: REGRESSION: clock rollback revived an expired offer")
