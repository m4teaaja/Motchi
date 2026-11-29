# D3D12 / DirectComposition renderer, draw list and DirectWrite text system (S02, GFX-01). Shipping library;
# Windows only. Depends on runtime.core, the Runtime V1 contract and platform.windows. No window, thread,
# network, provisioning or host code, and no fault injection.
include("${CMAKE_CURRENT_LIST_DIR}/cmake/MotchiShaders.cmake")

set(MOTCHI_GFX_HLSL "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ui.hlsl")
motchi_compile_shader(MOTCHI_GFX_UI_VS "${MOTCHI_GFX_HLSL}" VSMain vs_5_1 g_uiVS)
motchi_compile_shader(MOTCHI_GFX_UI_PS "${MOTCHI_GFX_HLSL}" PSMain ps_5_1 g_uiPS)

motchi_add_shipping_library(motchi_runtime_gfx STATIC
    SOURCES
        src/composition_surface.cpp
        src/draw_list.cpp
        src/gpu_device.cpp
        src/queue_signal.cpp
        src/renderer.cpp
        src/text_system.cpp
        "${MOTCHI_GFX_UI_VS}"
        "${MOTCHI_GFX_UI_PS}"
)
target_include_directories(motchi_runtime_gfx
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
target_link_libraries(motchi_runtime_gfx
    PUBLIC motchi_runtime_core motchi_platform_windows motchi_contract_runtime d3d12 dxgi dcomp dwrite)

# The HLSL source is exposed to tests (shader layout reflection) through this property only.
set_property(TARGET motchi_runtime_gfx PROPERTY MOTCHI_GFX_HLSL "${MOTCHI_GFX_HLSL}")
