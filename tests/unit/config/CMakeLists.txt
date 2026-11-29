# Unit tests for client/runtime/config (S03, MOD-02). Test-only: outputs go to <build>/test and nothing here is
# packaged. The model test harness header is shared from tests/unit/model (same owner).
function(motchi_add_config_test name source)
    motchi_add_test_executable(${name} SOURCES ${source} LIBS motchi_runtime_config motchi_runtime_model motchi_runtime_core)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/tests/unit/model")
    set_tests_properties(${name} PROPERTIES LABELS "unit;config")
endfunction()

motchi_add_config_test(unit_config_root_names test_root_names.cpp)
motchi_add_config_test(unit_config_atomic test_atomic.cpp)
motchi_add_config_test(unit_config_persistence test_persistence.cpp)
motchi_add_config_test(unit_config_store test_store.cpp)
motchi_add_config_test(unit_config_presets test_presets.cpp)
motchi_add_config_test(unit_config_import test_import.cpp)