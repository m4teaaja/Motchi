# Runtime model: typed settings, module registry, demo catalog, notifications, FPS Display and the host
# frame-sample consumer. Portable C++20 state only: no renderer, UI, gfx, OS, network or host code. Depends on
# motchi_runtime_core (and through it the Runtime V1 contract).
motchi_add_shipping_library(motchi_runtime_model STATIC
    SOURCES
        src/demo_modules.cpp
        src/fps_display.cpp
        src/frame_sample.cpp
        src/ids.cpp
        src/module_registry.cpp
        src/notifications.cpp
        src/setting.cpp
)
target_include_directories(motchi_runtime_model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_model PUBLIC motchi_runtime_core)
