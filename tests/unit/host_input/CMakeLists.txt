# Unit tests for the pure SDL3 to Runtime V1 input translation (client/host/common, sdl3_input). Test-only:
# outputs go to <build>/test and nothing here is packaged. The harness is shared with tests/unit/model.
motchi_add_test_executable(unit_host_input SOURCES test_sdl3_input.cpp LIBS motchi_host_common)
target_include_directories(unit_host_input PRIVATE "${CMAKE_SOURCE_DIR}/tests/unit/model")
set_tests_properties(unit_host_input PROPERTIES LABELS "unit;host_input")
