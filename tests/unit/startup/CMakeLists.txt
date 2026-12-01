motchi_add_test_executable(unit_startup_controller
    SOURCES test_startup_controller.cpp
    LIBS motchi_startup_shell
)
target_include_directories(unit_startup_controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(unit_startup_controller PRIVATE
    MOTCHI_STARTUP_FIXTURES="${PROJECT_SOURCE_DIR}/contracts/startup/fixtures/pipe-v2")
set_tests_properties(unit_startup_controller PROPERTIES LABELS "unit;startup")
