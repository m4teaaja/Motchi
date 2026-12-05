motchi_add_test_executable(unit_startup_controller
    SOURCES test_startup_controller.cpp test_image_pin.cpp test_host_startup_handshake.cpp
    LIBS motchi_startup_shell
)
target_include_directories(unit_startup_controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(unit_startup_controller PRIVATE "${PROJECT_SOURCE_DIR}/client/host/standalone/include")
target_compile_definitions(unit_startup_controller PRIVATE
    MOTCHI_STARTUP_FIXTURES="${PROJECT_SOURCE_DIR}/contracts/startup/fixtures/pipe-v2")
set_tests_properties(unit_startup_controller PROPERTIES LABELS "unit;startup")

motchi_add_test_executable(unit_startup_pipe_v2_cancel
    SOURCES test_pipe_v2_cancel_read.cpp
    LIBS motchi_startup_shell)
set_tests_properties(unit_startup_pipe_v2_cancel PROPERTIES LABELS "unit;startup;cancel")

motchi_add_test_executable(unit_startup_adapter_loop
    SOURCES test_adapter_loop.cpp
    LIBS motchi_startup_shell)
set_tests_properties(unit_startup_adapter_loop PROPERTIES LABELS "unit;startup;cancel")

motchi_add_test_executable(unit_runtime_retirement
    SOURCES test_runtime_retirement.cpp
    LIBS motchi_startup_shell)
set_tests_properties(unit_runtime_retirement PROPERTIES LABELS "unit;startup;custody")

motchi_add_test_executable(unit_startup_process_retirement
    SOURCES test_process_retirement.cpp
    LIBS motchi_startup_shell)
set_tests_properties(unit_startup_process_retirement PROPERTIES LABELS "unit;startup;custody")

motchi_add_test_executable(unit_startup_helper_process_pipe_exit
    SOURCES test_helper_process_pipe_exit.cpp
    LIBS motchi_startup_shell)
set_tests_properties(unit_startup_helper_process_pipe_exit PROPERTIES LABELS "unit;startup;cancel")

# Manual local process-pair smoke only. It is omitted whenever a network
# enrollment manifest is configured, and is never part of aggregate CTest.
if(NOT MOTCHI_ENROLLMENT_MANIFEST_SHA256)
    motchi_add_test_executable(startup_helper_pair_smoke NO_TEST
        SOURCES test_helper_process.cpp
        LIBS motchi_startup_shell)
    target_include_directories(startup_helper_pair_smoke PRIVATE "${CMAKE_BINARY_DIR}/generated")
    # Each smoke gets its own output folder, so each POST_BUILD copy has one producer.
    set_target_properties(startup_helper_pair_smoke PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/pair-smoke")
    add_dependencies(startup_helper_pair_smoke motchi_provisioner)
    add_custom_command(TARGET startup_helper_pair_smoke POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${MOTCHI_SHIP_DIR}/bin/motchi_provisioner.exe"
            "$<TARGET_FILE_DIR:startup_helper_pair_smoke>/motchi_provisioner.exe"
        VERBATIM)

    # Manual local start/stop race smoke against the real helper pair. Never part of CTest.
    motchi_add_test_executable(startup_helper_pair_race_smoke NO_TEST
        SOURCES test_helper_pair_race.cpp
        LIBS motchi_startup_shell)
    target_include_directories(startup_helper_pair_race_smoke PRIVATE "${CMAKE_BINARY_DIR}/generated")
    set_target_properties(startup_helper_pair_race_smoke PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${MOTCHI_TEST_DIR}/pair-race-smoke")
    add_dependencies(startup_helper_pair_race_smoke motchi_provisioner)
    add_custom_command(TARGET startup_helper_pair_race_smoke POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${MOTCHI_SHIP_DIR}/bin/motchi_provisioner.exe"
            "$<TARGET_FILE_DIR:startup_helper_pair_race_smoke>/motchi_provisioner.exe"
        VERBATIM)

    # Manual process-death smoke against the real HelperProcess and helper. Never CTest.
    motchi_add_test_executable(startup_helper_process_death_smoke NO_TEST
        SOURCES test_helper_process_death.cpp
        LIBS motchi_startup_shell)
    target_include_directories(startup_helper_process_death_smoke PRIVATE "${CMAKE_BINARY_DIR}/generated")
    # Dedicated directory: the pair smokes' POST_BUILD copies write MOTCHI_TEST_DIR/bin.
    set(_startup_helper_process_death_dir "${MOTCHI_TEST_DIR}/process-death-smoke")
    set_target_properties(startup_helper_process_death_smoke PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${_startup_helper_process_death_dir}")
    set(_startup_helper_process_death_copy "${_startup_helper_process_death_dir}/motchi_provisioner.exe")
    add_custom_command(OUTPUT "${_startup_helper_process_death_copy}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_startup_helper_process_death_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${MOTCHI_SHIP_DIR}/bin/motchi_provisioner.exe"
            "${_startup_helper_process_death_copy}"
        DEPENDS motchi_provisioner "${MOTCHI_SHIP_DIR}/bin/motchi_provisioner.exe"
        VERBATIM)
    add_custom_target(startup_helper_process_death_helper DEPENDS "${_startup_helper_process_death_copy}")
    add_dependencies(startup_helper_process_death_smoke startup_helper_process_death_helper)
endif()

# Manual one-shot local QA only. The target digest/length are compiled from the
# independently TUF-verified disposable smoke export; this target is never CTest.
set(MOTCHI_SIGNED_SMOKE_SHA256 "2d16c90fd03532ee91d5b301e77af80416f65f5b904c1a885364ed45cfb36854"
    CACHE STRING "Exact target digest for the disposable standalone runtime smoke")
set(MOTCHI_SIGNED_SMOKE_BYTES "3071488" CACHE STRING "Exact target length for the disposable standalone runtime smoke")
if(MOTCHI_SIGNED_SMOKE_SHA256 STREQUAL "2d16c90fd03532ee91d5b301e77af80416f65f5b904c1a885364ed45cfb36854"
   AND MOTCHI_SIGNED_SMOKE_BYTES STREQUAL "3071488")
    motchi_add_test_executable(startup_signed_runtime_smoke NO_TEST
        SOURCES test_signed_runtime_smoke.cpp
        LIBS motchi_startup_shell shell32 ole32 bcrypt)
    target_compile_definitions(startup_signed_runtime_smoke PRIVATE MOTCHI_SIGNED_SMOKE_BYTES=${MOTCHI_SIGNED_SMOKE_BYTES})
endif()
