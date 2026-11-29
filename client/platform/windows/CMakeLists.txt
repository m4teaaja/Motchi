# Windows platform basics: include policy, RAII handles, monotonic clock, UTF-16 conversion, bounded
# queue. Windows SDK and low-level primitives only. No runtime, shell, release, network or hook code.
motchi_add_shipping_library(motchi_platform_windows STATIC
    SOURCES
        src/utf16.cpp
)
target_include_directories(motchi_platform_windows PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(motchi_platform_windows PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
