motchi_add_test_executable(unit_ui
    SOURCES test_main.cpp test_ui.cpp test_regressions.cpp test_runtime_input.cpp
    LIBS motchi_runtime_clickgui)
set_tests_properties(unit_ui PROPERTIES LABELS "unit;ui")
