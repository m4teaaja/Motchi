// Provenance: reference A native/src/app/config_store.h (SHA-256 a330005b98f65df1a1e295934b650bfe9a7e58cbd91991dee9a5c553aa517f6a),
// `ColumnState` and `GuiState` moved out of the store into the model; members unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <array>

#include "motchi/model/module_registry.h"

namespace motchi::app {

// Click GUI column layout. The model owns it so it persists with the settings (ARCHITECTURE.md,
// Configuration: "Runtime model solely owns setting IDs, validators, schema, UI layout and presets").
struct ColumnState {
    bool custom = false;  // false = default centred placement
    float x = 0, y = 0;   // DIPs from the viewport's top-left corner
    bool collapsed = false;
};

struct GuiState {
    std::array<ColumnState, kCategoryCount> columns{};
};

}  // namespace motchi::app
