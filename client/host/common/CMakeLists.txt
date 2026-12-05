motchi_add_shipping_library(motchi_host_common STATIC SOURCES src/session.cpp src/sdl3_input.cpp src/event_gate.cpp)
target_include_directories(motchi_host_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_host_common PUBLIC motchi_contract_runtime PRIVATE motchi_runtime_core)
