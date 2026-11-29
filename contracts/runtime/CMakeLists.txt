# Runtime V1 contract: header-only, standard C types only.
motchi_add_shipping_library(motchi_contract_runtime INTERFACE)
target_include_directories(motchi_contract_runtime INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")