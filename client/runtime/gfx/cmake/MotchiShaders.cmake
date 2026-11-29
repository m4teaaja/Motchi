# Build-time HLSL compilation with FXC from the locked Windows SDK (S02, GFX-01).
#
# Adapted from reference A native/cmake/Shaders.cmake (MIT, Copyright (c) 2026 The Motchi authors; provenance
# and SHA-256 in client/runtime/gfx/NOTICE-A.md). Changes: the FXC binary is verified against
# build/toolchains/toolchain-lock.json (tools.windows_sdk.fxc_x64_sha256) under MOTCHI_TOOLCHAIN_POLICY STRICT
# (REPORT only records the identity), and the generated headers stay inside this target's binary directory.
# Shaders are compiled at build time and embedded, so the runtime needs no shader compiler.
#
# This is a local equivalent kept inside the gfx owner's path; the proposed move to build/toolchains/cmake is in
# docs/handoffs/S02.md.

find_program(MOTCHI_FXC fxc.exe
    HINTS "$ENV{WindowsSdkVerBinPath}x64" "$ENV{WindowsSdkBinPath}$ENV{WindowsSDKVersion}x64"
    NO_CACHE
    REQUIRED)

file(SHA256 "${MOTCHI_FXC}" _motchi_fxc_sha256)
file(READ "${CMAKE_SOURCE_DIR}/build/toolchains/toolchain-lock.json" _motchi_fxc_lock)
string(JSON _motchi_fxc_locked GET "${_motchi_fxc_lock}" tools windows_sdk fxc_x64_sha256)
if(NOT _motchi_fxc_sha256 STREQUAL _motchi_fxc_locked)
    if(MOTCHI_TOOLCHAIN_POLICY STREQUAL "STRICT")
        message(FATAL_ERROR "fxc.exe SHA-256 ${_motchi_fxc_sha256} does not match the toolchain lock "
                            "(${_motchi_fxc_locked}). Use the locked Windows SDK or the REPORT policy.")
    endif()
    message(STATUS "Motchi toolchain (REPORT): fxc.exe SHA-256 ${_motchi_fxc_sha256} differs from the lock")
else()
    message(STATUS "Motchi toolchain: fxc.exe matches the lock (${_motchi_fxc_sha256})")
endif()
set(MOTCHI_FXC_SHA256 "${_motchi_fxc_sha256}")

# motchi_compile_shader(<out_var> <hlsl> <entry> <profile> <variable>)
function(motchi_compile_shader out_var hlsl entry profile var)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders/${var}.h")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND "${MOTCHI_FXC}" /nologo /O3 /WX /Qstrip_debug /Qstrip_reflect
                /T ${profile} /E ${entry} /Vn ${var} /Fh "${out}" "${hlsl}"
        DEPENDS "${hlsl}"
        COMMENT "Compiling ${var} (${profile})"
        VERBATIM)
    set(${out_var} "${out}" PARENT_SCOPE)
endfunction()
