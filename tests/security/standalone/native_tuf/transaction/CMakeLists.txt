cmake_minimum_required(VERSION 3.25)
project(MotchiNativeTufTransactionTest LANGUAGES CXX)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The native trust-state transaction requires pinned Windows x64 MSVC")
endif()
get_filename_component(MOTCHI_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../" ABSOLUTE)
file(READ "${MOTCHI_REPO_ROOT}/build/toolchains/toolchain-lock.json" MOTCHI_LOCK)
string(JSON MOTCHI_CMAKE_VERSION GET "${MOTCHI_LOCK}" tools cmake version)
string(JSON MOTCHI_MSVC_VERSION GET "${MOTCHI_LOCK}" tools msvc compiler_version)
string(JSON MOTCHI_NINJA_VERSION GET "${MOTCHI_LOCK}" tools ninja version)
string(JSON MOTCHI_SDK_VERSION GET "${MOTCHI_LOCK}" tools windows_sdk version)
execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" --version OUTPUT_VARIABLE MOTCHI_RESOLVED_NINJA
    OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE MOTCHI_NINJA_RESULT)
string(REGEX REPLACE "[\\\\/]+$" "" MOTCHI_RESOLVED_SDK "$ENV{WindowsSDKVersion}")
if(NOT CMAKE_VERSION STREQUAL MOTCHI_CMAKE_VERSION OR
   NOT CMAKE_CXX_COMPILER_VERSION STREQUAL MOTCHI_MSVC_VERSION OR
   NOT MOTCHI_NINJA_RESULT EQUAL 0 OR NOT MOTCHI_RESOLVED_NINJA STREQUAL MOTCHI_NINJA_VERSION OR
   NOT MOTCHI_RESOLVED_SDK STREQUAL MOTCHI_SDK_VERSION)
    message(FATAL_ERROR "Transaction test requires the exact locked CMake, Ninja, MSVC, and Windows SDK versions")
endif()
include("${MOTCHI_REPO_ROOT}/build/toolchains/cmake/MotchiHardening.cmake")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
file(READ "${MOTCHI_REPO_ROOT}/client/provisioner/native-qa/dependency-lock.json" MOTCHI_DEPENDENCY_LOCK)
string(JSON MOTCHI_JSON_VERSION GET "${MOTCHI_DEPENDENCY_LOCK}" nlohmann_json version)
string(JSON MOTCHI_JSON_URL GET "${MOTCHI_DEPENDENCY_LOCK}" nlohmann_json archive)
string(JSON MOTCHI_JSON_SHA256 GET "${MOTCHI_DEPENDENCY_LOCK}" nlohmann_json archive_sha256)
string(LENGTH "${MOTCHI_JSON_SHA256}" MOTCHI_JSON_SHA256_LENGTH)
if(NOT MOTCHI_JSON_VERSION STREQUAL "3.12.0" OR
   NOT MOTCHI_JSON_URL STREQUAL "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz" OR
   NOT MOTCHI_JSON_SHA256_LENGTH EQUAL 64 OR
   NOT MOTCHI_JSON_SHA256 MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Transaction test requires the pinned nlohmann/json 3.12.0 dependency lock")
endif()
include(FetchContent)
FetchContent_Declare(nlohmann_json
    URL "${MOTCHI_JSON_URL}"
    URL_HASH "SHA256=${MOTCHI_JSON_SHA256}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(nlohmann_json)
add_executable(native_tuf_transaction_test ../store/store.cpp ../codec/codec.cpp transaction_test.cpp)
target_include_directories(native_tuf_transaction_test PRIVATE ../store ../codec)
target_link_libraries(native_tuf_transaction_test PRIVATE motchi_hardening nlohmann_json::nlohmann_json advapi32 ole32 shell32)
set(MOTCHI_TRANSACTION_FIXTURES "${MOTCHI_REPO_ROOT}/contracts/artifact/fixtures/standalone-qa-state-v1")
set(MOTCHI_TRANSACTION_REQUIRED_FIXTURES
    enrollment/valid/marker.json
    valid/minimal.json
    valid/populated.json
    invalid/wrong_root--binding.json)
foreach(fixture IN LISTS MOTCHI_TRANSACTION_REQUIRED_FIXTURES)
    if(NOT EXISTS "${MOTCHI_TRANSACTION_FIXTURES}/${fixture}" OR IS_DIRECTORY "${MOTCHI_TRANSACTION_FIXTURES}/${fixture}")
        message(FATAL_ERROR "Required DS-08 transaction fixture is missing: ${fixture}")
    endif()
endforeach()
target_compile_definitions(native_tuf_transaction_test PRIVATE MOTCHI_STORE_TESTING=1 MOTCHI_CODEC_TESTING=1 MOTCHI_TRANSACTION_FIXTURES="${MOTCHI_TRANSACTION_FIXTURES}")

# Keep the process-restart cases outside every product and shipping graph while
# making their exact standalone executable discoverable to CI and CTest.
include(CTest)
if(BUILD_TESTING)
    add_test(NAME native_tuf_transaction_restart COMMAND native_tuf_transaction_test)
    set_tests_properties(native_tuf_transaction_restart PROPERTIES
        WORKING_DIRECTORY "${MOTCHI_REPO_ROOT}"
        TIMEOUT 120
        LABELS "security;native_tuf;ds08")
    add_test(NAME native_tuf_transaction_ancestor_junction
        COMMAND native_tuf_transaction_test --ancestor-junction)
    set_tests_properties(native_tuf_transaction_ancestor_junction PROPERTIES
        WORKING_DIRECTORY "${MOTCHI_REPO_ROOT}"
        TIMEOUT 20
        SKIP_RETURN_CODE 2
        LABELS "security;native_tuf;ds08")
endif()

file(SHA256 "${MOTCHI_REPO_ROOT}/build/toolchains/toolchain-lock.json" MOTCHI_TOOLCHAIN_LOCK_SHA256)
file(SHA256 "${MOTCHI_REPO_ROOT}/client/provisioner/native-qa/dependency-lock.json" MOTCHI_DEPENDENCY_LOCK_SHA256)
set(MOTCHI_INPUT_EVIDENCE "{}")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" schema "1")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" toolchain_lock_sha256 "\"${MOTCHI_TOOLCHAIN_LOCK_SHA256}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" cmake "\"${CMAKE_VERSION}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" ninja "\"${MOTCHI_RESOLVED_NINJA}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" msvc "\"${CMAKE_CXX_COMPILER_VERSION}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" windows_sdk "\"${MOTCHI_RESOLVED_SDK}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" dependency_lock_sha256 "\"${MOTCHI_DEPENDENCY_LOCK_SHA256}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" nlohmann_json_version "\"${MOTCHI_JSON_VERSION}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" nlohmann_json_archive_sha256 "\"${MOTCHI_JSON_SHA256}\"")
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" fixture_root "\"contracts/artifact/fixtures/standalone-qa-state-v1\"")
set(MOTCHI_FIXTURE_EVIDENCE "{}")
foreach(fixture IN LISTS MOTCHI_TRANSACTION_REQUIRED_FIXTURES)
    file(SHA256 "${MOTCHI_TRANSACTION_FIXTURES}/${fixture}" fixture_sha256)
    string(JSON MOTCHI_FIXTURE_EVIDENCE SET "${MOTCHI_FIXTURE_EVIDENCE}" "${fixture}" "\"${fixture_sha256}\"")
endforeach()
string(JSON MOTCHI_INPUT_EVIDENCE SET "${MOTCHI_INPUT_EVIDENCE}" fixtures "${MOTCHI_FIXTURE_EVIDENCE}")
file(WRITE "${CMAKE_BINARY_DIR}/ds08-transaction-inputs.json" "${MOTCHI_INPUT_EVIDENCE}\n")
