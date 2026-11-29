motchi_add_test_executable(unit_startup_controller
    SOURCES test_startup_controller.cpp
    LIBS motchi_startup_shell
)
target_include_directories(unit_startup_controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(unit_startup_controller PROPERTIES LABELS "unit;startup")
