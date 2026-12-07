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
include(FetchContent)
FetchContent_Declare(nlohmann_json SOURCE_DIR "${MOTCHI_REPO_ROOT}/out/deps/json")
FetchContent_MakeAvailable(nlohmann_json)
add_executable(native_tuf_transaction_test ../store/store.cpp ../codec/codec.cpp transaction_test.cpp)
target_include_directories(native_tuf_transaction_test PRIVATE ../store ../codec)
target_link_libraries(native_tuf_transaction_test PRIVATE motchi_hardening nlohmann_json::nlohmann_json advapi32 ole32 shell32)
target_compile_definitions(native_tuf_transaction_test PRIVATE MOTCHI_STORE_TESTING=1 MOTCHI_CODEC_TESTING=1 MOTCHI_TRANSACTION_FIXTURES="${MOTCHI_REPO_ROOT}/contracts/artifact/fixtures/standalone-qa-state-v1")

include(CTest)
if(BUILD_TESTING)
    add_test(NAME native_tuf_transaction_restart COMMAND native_tuf_transaction_test)
    set_tests_properties(native_tuf_transaction_restart PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        TIMEOUT 120
        LABELS "security;native_tuf;ds08")
endif()
