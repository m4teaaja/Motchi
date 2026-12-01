# Standalone development and QA startup surface. No network or launch implementation lives here.
motchi_add_shipping_library(motchi_startup_shell STATIC
    SOURCES
        src/pipe_v2_reader.cpp
        src/startup_controller.cpp
        src/startup_window.cpp
)
target_include_directories(motchi_startup_shell PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_startup_shell PUBLIC motchi_contract_startup motchi_platform_windows)
target_compile_definitions(motchi_startup_shell PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(motchi_startup_shell PUBLIC comctl32 user32 gdi32)
