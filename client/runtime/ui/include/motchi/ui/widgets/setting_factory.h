// Reference A: native/src/ui/widgets/setting_factory.h (SHA-256 327d8d047ff4f6cbf43aec9188f2d7895fb477a01f7f64eee40f38575e154018).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <memory>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

// Maps a setting kind to its widget. The only place that knows about every component type.
struct WidgetBuildBudget {
    static constexpr size_t kMaxGroupDepth = 8;
    static constexpr size_t kMaxWidgets = 1024;

    size_t remaining = kMaxWidgets;
    bool limited = false;

    bool reserveWidget();
    // Count the entire setting subtree before allocation. Only admitted settings contribute
    // conditional visibility and consume the shared ClickGUI budget.
    bool reserveSetting(const app::Setting& setting, bool& conditional);
};

std::unique_ptr<SettingWidget> createSettingWidget(WidgetEnv& env, app::Setting& setting);

}  // namespace motchi::ui
