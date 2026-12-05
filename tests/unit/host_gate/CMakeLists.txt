# Event-gate and surface-tracker tests against the real host Session lifecycle.
motchi_add_test_executable(host_gate SOURCES event_gate.cpp LIBS motchi_host_common)
set_tests_properties(host_gate PROPERTIES LABELS "unit;host_gate" TIMEOUT 15)
