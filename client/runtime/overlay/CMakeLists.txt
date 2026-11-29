# Instance-owned overlay: render thread, scheduling, window, GPU lifetime, stop/quarantine and the
# content-provider seam (S02, GFX-02). Shipping library; Windows only. No UI widgets, host, provisioning,
# network, development commands or fault injection.
motchi_add_shipping_library(motchi_runtime_overlay STATIC
    SOURCES
        src/overlay.cpp
        src/overlay_window.cpp
        src/pinned_thread_win.cpp
        src/recovery_policy.cpp
        src/surface_state.cpp
)
target_include_directories(motchi_runtime_overlay PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_overlay
    PUBLIC motchi_runtime_gfx motchi_runtime_core motchi_platform_windows motchi_contract_runtime user32)
