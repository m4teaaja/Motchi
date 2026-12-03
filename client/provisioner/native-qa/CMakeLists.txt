cmake_minimum_required(VERSION 3.25)
project(MotchiNativeQaHelper LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The native QA helper requires Windows x64 MSVC")
endif()

set(MOTCHI_SODIUM_INCLUDE "" CACHE PATH "Headers from verified libsodium 1.0.22")
set(MOTCHI_SODIUM_LIBRARY "" CACHE FILEPATH "Verified static libsodium 1.0.22 library")
set(MOTCHI_SODIUM_LIB_SHA256 "" CACHE STRING "Pinned SHA-256 for static libsodium")
if(NOT EXISTS "${MOTCHI_SODIUM_INCLUDE}/sodium.h" OR NOT EXISTS "${MOTCHI_SODIUM_LIBRARY}")
    message(FATAL_ERROR "Pass verified libsodium 1.0.22 headers and static library")
endif()
file(SHA256 "${MOTCHI_SODIUM_LIBRARY}" actual_sodium_digest)
string(TOLOWER "${MOTCHI_SODIUM_LIB_SHA256}" expected_sodium_digest)
if(NOT actual_sodium_digest STREQUAL expected_sodium_digest)
    message(FATAL_ERROR "libsodium library digest does not match the recorded pin")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../../build/toolchains/cmake/MotchiHardening.cmake")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
include(FetchContent)
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(nlohmann_json)

add_executable(motchi_provisioner
    unenrolled_qa_helper.cpp
    synthetic_verifier.cpp)
target_compile_definitions(motchi_provisioner PRIVATE SODIUM_STATIC)
target_include_directories(motchi_provisioner PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../contracts/startup/include")
target_include_directories(motchi_provisioner SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(motchi_provisioner PRIVATE motchi_hardening nlohmann_json::nlohmann_json
    "${MOTCHI_SODIUM_LIBRARY}" advapi32)

# The scoped test executable is never part of the helper image or shipping graph.
enable_testing()
add_executable(native_handoff_verifier_test
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/security/handoff/native_verifier_test.cpp"
    synthetic_verifier.cpp)
target_compile_definitions(native_handoff_verifier_test PRIVATE SODIUM_STATIC)
target_include_directories(native_handoff_verifier_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../contracts/startup/include")
target_include_directories(native_handoff_verifier_test SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(native_handoff_verifier_test PRIVATE motchi_hardening nlohmann_json::nlohmann_json
    "${MOTCHI_SODIUM_LIBRARY}" advapi32)
add_test(NAME native_handoff_verifier_test COMMAND native_handoff_verifier_test)
