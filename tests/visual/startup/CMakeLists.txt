motchi_add_test_executable(visual_startup_window
    SOURCES test_startup_window.cpp
    LIBS motchi_startup_shell
    ARGS --headless
)
target_link_libraries(visual_startup_window PRIVATE oleacc)
target_include_directories(visual_startup_window PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(visual_startup_window PROPERTIES LABELS "visual;startup")

add_test(NAME visual_startup_window.foreground COMMAND visual_startup_window --foreground-only)
set_tests_properties(visual_startup_window.foreground PROPERTIES LABELS "visual;startup;desktop;foreground" RUN_SERIAL TRUE)
