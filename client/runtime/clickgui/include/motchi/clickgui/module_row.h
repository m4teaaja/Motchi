// Reference A: native/src/clickgui/module_row.h (SHA-256 99b99a2da007807aa137a5d19b3cd21312925affcef38ac5d70a65531e1d373a).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <memory>
#include <string_view>
#include <vector>

#include "motchi/model/module_registry.h"
#include "motchi/ui/widget.h"

namespace motchi::ui { struct WidgetBuildBudget; }

namespace motchi::clickgui {

// One module: compact toggle row plus its inline, animated settings area.
class ModuleRow final : public ui::Widget {
public:
    ModuleRow(ui::WidgetEnv& env, app::Module& module, ui::WidgetBuildBudget& budget);

    float layout(ui::UiContext& ctx, float x, float y, float width) override;
    void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;
    ui::Widget* hitTest(Vec2 p) override;
    bool onMouseDown(ui::UiContext& ctx, const ui::MouseEvent& e) override;
    void onHover(ui::UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }
    [[nodiscard]] std::string_view tooltip() const override { return module_.description(); }
    [[nodiscard]] bool reaches(const ui::Widget* w) const override;

    void setFilter(std::string_view query);
    void setExpanded(bool expanded);
    [[nodiscard]] bool expanded() const { return expand_.isOpen(); }
    [[nodiscard]] bool filteredIn() const { return filter_.target() > 0.5f; }
    [[nodiscard]] bool occupiesSpace() const { return filter_.value() > 0.0f; }
    [[nodiscard]] app::Module& module() { return module_; }
    // True when a setting's visibility depends on other settings: value changes may relayout.
    [[nodiscard]] bool hasConditionalSettings() const { return conditional_; }
    [[nodiscard]] const std::vector<std::unique_ptr<ui::SettingWidget>>& settings() const { return settings_; }

private:
    app::Module& module_;
    std::vector<std::unique_ptr<ui::SettingWidget>> settings_;
    ui::Anim hover_, enabled_, filter_;
    ui::Expander expand_;
    RectF row_;
    float settingsHeight_ = 0;
    bool conditional_ = false;
};

}  // namespace motchi::clickgui
