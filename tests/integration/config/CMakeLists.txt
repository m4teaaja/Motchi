# Integration tests for client/runtime/config (S03, MOD-02): real worker thread, real files, a second process.
# Test-only: outputs go to <build>/test and nothing here is packaged. Shares the harness and file helpers from
# tests/unit (same owner).
motchi_add_test_executable(integration_config_store
    SOURCES test_config_integration.cpp
    LIBS motchi_runtime_config motchi_runtime_model motchi_runtime_core)
target_include_directories(integration_config_store PRIVATE
    "${CMAKE_SOURCE_DIR}/tests/unit/model" "${CMAKE_SOURCE_DIR}/tests/unit/config")
set_tests_properties(integration_config_store PROPERTIES LABELS "integration;config" TIMEOUT 120)
