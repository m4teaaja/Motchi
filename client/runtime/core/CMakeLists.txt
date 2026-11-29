# Shared native primitives (portable C++20). Depends only on the Runtime V1 contract. No OS headers,
# renderer, provisioning, network or host code.
motchi_add_shipping_library(motchi_runtime_core STATIC
    SOURCES
        src/color.cpp
        src/json.cpp
        src/log.cpp
        src/thread.cpp
        src/utf8.cpp
        src/runtime_status.cpp
)
target_include_directories(motchi_runtime_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_core PUBLIC motchi_contract_runtime)
