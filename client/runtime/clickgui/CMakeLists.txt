motchi_add_shipping_library(motchi_runtime_clickgui STATIC
    SOURCES
        src/category_panel.cpp
        src/click_gui.cpp
        src/module_row.cpp
        src/search_bar.cpp
)
target_include_directories(motchi_runtime_clickgui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_clickgui PUBLIC motchi_runtime_ui)
