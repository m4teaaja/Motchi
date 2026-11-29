motchi_add_shipping_library(motchi_runtime_ui STATIC
    SOURCES
        src/animation.cpp
        src/input.cpp
        src/theme.cpp
        src/widget.cpp
        src/widgets/basic_widgets.cpp
        src/widgets/color_picker.cpp
        src/widgets/dropdown.cpp
        src/widgets/preset_bar.cpp
        src/widgets/setting_factory.cpp
        src/widgets/setting_group.cpp
        src/widgets/slider.cpp
        src/widgets/text_field.cpp
)
target_include_directories(motchi_runtime_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(motchi_runtime_ui PUBLIC motchi_runtime_core motchi_runtime_model motchi_runtime_config motchi_runtime_gfx motchi_contract_runtime)
