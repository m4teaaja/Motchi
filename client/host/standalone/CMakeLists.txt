motchi_add_shipping_library(motchi_standalone_runtime STATIC
    SOURCES src/runtime.cpp src/clipboard.cpp src/settings_checkpoint.cpp)
target_include_directories(motchi_standalone_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_standalone_runtime PUBLIC motchi_contract_runtime
    PRIVATE motchi_host_common motchi_runtime_overlay motchi_runtime_clickgui user32)
motchi_add_shipping_library(motchi_standalone_desktop STATIC SOURCES src/desktop.cpp src/startup_handshake.cpp)
target_include_directories(motchi_standalone_desktop PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_standalone_desktop PUBLIC motchi_host_common motchi_platform_windows
    PRIVATE motchi_runtime_core user32 gdi32)
add_executable(motchi_standalone WIN32 src/main.cpp)
target_link_libraries(motchi_standalone PRIVATE motchi_hardening motchi_standalone_runtime
    motchi_standalone_desktop motchi_runtime_core shell32 ole32)
set_target_properties(motchi_standalone PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_SHIP_DIR}/bin")

add_executable(motchi_standalone_startup WIN32 src/startup_main.cpp)
target_link_libraries(motchi_standalone_startup PRIVATE motchi_hardening motchi_startup_shell
    shell32 ole32 bcrypt)
set_target_properties(motchi_standalone_startup PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_SHIP_DIR}/bin")
