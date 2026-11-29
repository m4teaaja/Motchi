# Unit tests for client/runtime/model and the core json parser (S03, MOD-01). Test-only: outputs go to
# <build>/test and nothing here is packaged.
function(motchi_add_model_test name source)
    motchi_add_test_executable(${name} SOURCES ${source} LIBS motchi_runtime_model motchi_runtime_core)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(${name} PROPERTIES LABELS "unit;model")
endfunction()

motchi_add_model_test(unit_model_settings test_settings.cpp)
motchi_add_model_test(unit_model_registry test_registry.cpp)
motchi_add_model_test(unit_model_fps test_fps.cpp)
motchi_add_model_test(unit_core_json test_json.cpp)
