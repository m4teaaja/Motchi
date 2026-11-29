# Startup contract: standalone pipe binding constants (data only, no I/O).
motchi_add_shipping_library(motchi_contract_startup INTERFACE)
target_include_directories(motchi_contract_startup INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")