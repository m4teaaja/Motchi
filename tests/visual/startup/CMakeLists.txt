motchi_add_test_executable(visual_startup_window
    SOURCES test_startup_window.cpp
    LIBS motchi_startup_shell
)
target_link_libraries(visual_startup_window PRIVATE oleacc)
target_include_directories(visual_startup_window PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(visual_startup_window PROPERTIES LABELS "visual;startup;desktop")
