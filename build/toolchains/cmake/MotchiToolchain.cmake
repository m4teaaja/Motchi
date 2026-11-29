# Toolchain identity check against build/toolchains/toolchain-lock.json.
#
# MOTCHI_TOOLCHAIN_POLICY:
#   STRICT  every locked identity must match; any difference fails configuration (local and locked runners)
#   REPORT  differences are warnings; the resolved identity is still recorded (hosted CI runners, whose
#           images S00 cannot pin; see docs/handoffs/S00.md)
# The resolved identity is written to ${CMAKE_BINARY_DIR}/toolchain-identity.json as build evidence.

set(MOTCHI_TOOLCHAIN_LOCK "${CMAKE_SOURCE_DIR}/build/toolchains/toolchain-lock.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MOTCHI_TOOLCHAIN_LOCK}")
file(READ "${MOTCHI_TOOLCHAIN_LOCK}" _motchi_lock)

set(_motchi_mismatches "")

function(_motchi_expect label expected actual)
    if(NOT "${expected}" STREQUAL "${actual}")
        set(_motchi_mismatches "${_motchi_mismatches}\n  ${label}: locked '${expected}', resolved '${actual}'" PARENT_SCOPE)
    endif()
endfunction()

# CMake itself.
string(JSON _cmake_locked GET "${_motchi_lock}" tools cmake version)
_motchi_expect("cmake" "${_cmake_locked}" "${CMAKE_VERSION}")

# Ninja.
set(_ninja_version "not-ninja")
if(CMAKE_GENERATOR STREQUAL "Ninja")
    execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" --version OUTPUT_VARIABLE _ninja_version
                    OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _ninja_rc)
    if(NOT _ninja_rc EQUAL 0)
        set(_ninja_version "unavailable")
    endif()
endif()
string(JSON _ninja_locked GET "${_motchi_lock}" tools ninja version)
_motchi_expect("ninja" "${_ninja_locked}" "${_ninja_version}")

set(_sdk_version "")
if(MSVC)
    string(JSON _msvc_locked GET "${_motchi_lock}" tools msvc compiler_version)
    _motchi_expect("msvc cl (C++)" "${_msvc_locked}" "${CMAKE_CXX_COMPILER_VERSION}")
    _motchi_expect("msvc cl (C)" "${_msvc_locked}" "${CMAKE_C_COMPILER_VERSION}")
    # Windows SDK as selected by the developer environment (vcvars sets WindowsSDKVersion with a trailing \).
    set(_sdk_version "$ENV{WindowsSDKVersion}")
    string(REGEX REPLACE "[\\\\/]+$" "" _sdk_version "${_sdk_version}")
    string(JSON _sdk_locked GET "${_motchi_lock}" tools windows_sdk version)
    _motchi_expect("windows sdk" "${_sdk_locked}" "${_sdk_version}")
endif()

if(_motchi_mismatches)
    if(MOTCHI_TOOLCHAIN_POLICY STREQUAL "STRICT")
        message(FATAL_ERROR "Toolchain differs from build/toolchains/toolchain-lock.json:${_motchi_mismatches}")
    else()
        message(WARNING "Toolchain differs from the lock (policy ${MOTCHI_TOOLCHAIN_POLICY}); recorded as evidence:${_motchi_mismatches}")
    endif()
endif()

string(SHA256 _lock_digest "${_motchi_lock}")
set(_identity "{}")
string(JSON _identity SET "${_identity}" schema "1")
string(JSON _identity SET "${_identity}" policy "\"${MOTCHI_TOOLCHAIN_POLICY}\"")
string(JSON _identity SET "${_identity}" lock_sha256 "\"${_lock_digest}\"")
if(_motchi_mismatches)
    string(JSON _identity SET "${_identity}" matches_lock "false")
else()
    string(JSON _identity SET "${_identity}" matches_lock "true")
endif()
string(JSON _identity SET "${_identity}" cmake "\"${CMAKE_VERSION}\"")
string(JSON _identity SET "${_identity}" generator "\"${CMAKE_GENERATOR}\"")
string(JSON _identity SET "${_identity}" ninja "\"${_ninja_version}\"")
string(JSON _identity SET "${_identity}" c_compiler "\"${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}\"")
string(JSON _identity SET "${_identity}" cxx_compiler "\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\"")
string(JSON _identity SET "${_identity}" windows_sdk "\"${_sdk_version}\"")
file(WRITE "${CMAKE_BINARY_DIR}/toolchain-identity.json" "${_identity}\n")
message(STATUS "Motchi toolchain identity: ${CMAKE_BINARY_DIR}/toolchain-identity.json (policy ${MOTCHI_TOOLCHAIN_POLICY})")
