cmake_minimum_required(VERSION 3.25)
project(MotchiNativeTufFeasibility LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The verifier slice requires the pinned Windows x64 MSVC lane")
endif()

set(MOTCHI_SODIUM_INCLUDE "" CACHE PATH "Headers from the verified libsodium 1.0.22 source archive")
set(MOTCHI_SODIUM_LIBRARY "" CACHE FILEPATH "Static library built from the verified libsodium 1.0.22 source")
set(MOTCHI_SODIUM_LIB_SHA256 "" CACHE STRING "Verified SHA-256 of the static libsodium library")
if(NOT EXISTS "${MOTCHI_SODIUM_INCLUDE}/sodium.h" OR NOT EXISTS "${MOTCHI_SODIUM_LIBRARY}")
    message(FATAL_ERROR "Pass the verified libsodium 1.0.22 headers and static library")
endif()

file(SHA256 "${MOTCHI_SODIUM_LIBRARY}" actual_sodium_digest)
string(TOLOWER "${MOTCHI_SODIUM_LIB_SHA256}" expected_sodium_digest)
if(NOT actual_sodium_digest STREQUAL expected_sodium_digest)
    message(FATAL_ERROR "The libsodium library must match its recorded digest")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../../../build/toolchains/cmake/MotchiHardening.cmake")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

# JSON for Modern C++ is a test-only parser dependency. Pin the source archive
# and its upstream release SHA-256; it is not added to a shipping build graph.
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
include(FetchContent)
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(nlohmann_json)

add_library(native_tuf_verifier STATIC verifier.cpp metadata.cpp state/state.cpp)
target_compile_definitions(native_tuf_verifier PRIVATE SODIUM_STATIC)
target_include_directories(native_tuf_verifier PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(native_tuf_verifier SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(native_tuf_verifier PUBLIC nlohmann_json::nlohmann_json PRIVATE
    motchi_hardening
    "${MOTCHI_SODIUM_LIBRARY}"
    advapi32)

add_executable(native_tuf_profile_test verifier_cli.cpp)
target_compile_definitions(native_tuf_profile_test PRIVATE SODIUM_STATIC)
target_include_directories(native_tuf_profile_test SYSTEM PRIVATE "${MOTCHI_SODIUM_INCLUDE}")
target_link_libraries(native_tuf_profile_test PRIVATE motchi_hardening native_tuf_verifier)
