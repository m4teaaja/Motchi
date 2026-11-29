# Motchi native hardening policy.
#
# Adapted from reference A native/cmake/Hardening.cmake (MIT, Copyright (c) 2026 The Motchi authors;
# provenance and SHA-256 in build/toolchains/NOTICE-A.md). Changes: warnings are errors, C sources are
# covered, /ZH:SHA_256 source checksums, an equivalent GCC/Clang policy for the portable contract lane,
# and incremental linking removed from the default configuration flags.

add_library(motchi_hardening INTERFACE)

if(MSVC)
    target_compile_options(motchi_hardening INTERFACE
        /W4 /WX /utf-8 /Zc:preprocessor
        $<$<COMPILE_LANGUAGE:CXX>:/permissive- /Zc:__cplusplus /EHsc>
        /GS            # stack buffer security cookies
        /sdl           # additional SDL checks; security warnings are errors
        /guard:cf      # Control Flow Guard
        /Zi            # PDBs for diagnosis (never packaged)
        /ZH:SHA_256    # SHA-256 source checksums in PDBs
        $<$<CONFIG:Release,RelWithDebInfo>:/O2 /Gy /Gw>
    )
    target_compile_definitions(motchi_hardening INTERFACE
        _MSVC_STL_HARDENING=1   # bounds-checked std::span/vector/string operator[]
    )
    target_link_options(motchi_hardening INTERFACE
        /DYNAMICBASE    # ASLR
        /HIGHENTROPYVA  # 64-bit high-entropy ASLR
        /NXCOMPAT       # DEP
        /GUARD:CF       # Control Flow Guard tables
        /CETCOMPAT      # CET shadow stack compatible
        /DEBUG:FULL
        /INCREMENTAL:NO
        $<$<CONFIG:Release,RelWithDebInfo>:/OPT:REF /OPT:ICF>
    )
    # CMake's default Debug/RelWithDebInfo linker flags request incremental linking, which conflicts with
    # /INCREMENTAL:NO and /GUARD:CF. Remove it once, globally.
    foreach(kind EXE SHARED MODULE)
        foreach(cfg DEBUG RELWITHDEBINFO)
            string(REPLACE "/INCREMENTAL" "" _flags "${CMAKE_${kind}_LINKER_FLAGS_${cfg}}")
            set(CMAKE_${kind}_LINKER_FLAGS_${cfg} "${_flags}" CACHE STRING "" FORCE)
        endforeach()
    endforeach()
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(motchi_hardening INTERFACE
        -Wall -Wextra -Wpedantic -Werror
        -fstack-protector-strong
        $<$<CONFIG:Release,RelWithDebInfo>:-O2>
    )
else()
    message(FATAL_ERROR "Unsupported compiler for Motchi: ${CMAKE_C_COMPILER_ID}")
endif()

# DLL-only: resolve the image's own imports from System32 only (secure dependent loading). No shipping DLL
# exists in the foundation; the function is kept for the renderer/host owners.
function(motchi_harden_dll target)
    if(MSVC)
        target_link_options(${target} PRIVATE /DEPENDENTLOADFLAG:0x800)
    endif()
endfunction()
