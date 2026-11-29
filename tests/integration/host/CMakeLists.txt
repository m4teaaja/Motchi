motchi_add_test_executable(integration_host SOURCES session.cpp
    LIBS motchi_standalone_desktop motchi_standalone_runtime motchi_runtime_config NO_TEST)
foreach(case lifecycle readiness reentrancy quarantine input samples review-pairing review-release review-overflow review-window)
    add_test(NAME integration_host.${case} COMMAND integration_host ${case})
    set_tests_properties(integration_host.${case} PROPERTIES LABELS "integration;host" TIMEOUT 15)
endforeach()
add_test(NAME integration_host.review-checkpoint COMMAND integration_host review-checkpoint "${CMAKE_BINARY_DIR}")
set_tests_properties(integration_host.review-checkpoint PROPERTIES LABELS "integration;host" TIMEOUT 15)
