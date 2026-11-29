# Runtime configuration: scoped root, schema, atomic writes with recovery, one bounded coalescing persistence
# worker, mailbox, presets and import. Kernel32 only; no credentials, network, renderer or host code. The
# host supplies the root directory; this library never chooses a location.
motchi_add_shipping_library(motchi_runtime_config STATIC
    SOURCES
        src/atomic_write.cpp
        src/config_store.cpp
        src/file_system_win.cpp
        src/persistence.cpp
        src/schema.cpp
        src/scoped_root.cpp
)
target_include_directories(motchi_runtime_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_config PUBLIC motchi_runtime_model motchi_platform_windows)
