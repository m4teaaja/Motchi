// Reference A: native/src/clickgui/category_panel.h (SHA-256 83c7961125f1a30203de2e7d82cdcc77a6b0a1d261460c81d3c7b316c32f818b).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <memory>
#include <string_view>
#include <vector>

#include "motchi/config/config_store.h"
#include "motchi/model/module_registry.h"
#include "motchi/clickgui/module_row.h"
#include "motchi/ui/widget.h"

namespace motchi::clickgui {

// One floating category column: header, accent hairline and an independently scrolling list.
class CategoryPanel final : public ui::Layer {
public:
    CategoryPanel(ui::Animator& animator, app::ConfigStore* config, app::ModuleRegistry& registry,
                  app::Category category, app::ColumnState& state, ui::WidgetBuildBudget& budget);

    [[nodiscard]] RectF localBounds() const override { return {0, 0, width_, height_}; }
    ui::Widget* hitTest(Vec2 local) override;

    [[nodiscard]] bool inHeader(Vec2 local) const { return local.y >= 0 && local.y < headerHeight_ && local.x >= 0 && local.x < width_; }
    [[nodiscard]] bool inCollapseButton(Vec2 local) const;
    void toggleCollapsed();
    [[nodiscard]] bool collapsed() const { return state_.collapsed; }
    bool scrollBy(float delta);  // returns true if the content moved
    void setFilter(std::string_view query);
    void setMaxHeight(float h);
    // A module of this column changed state: repaint, or relayout if its settings' visibility
    // depends on other settings.
    void moduleChanged(const app::Module& module);
    // True when `w` belongs to this column and can currently take input.
    [[nodiscard]] bool reaches(const ui::Widget* w) const;

    [[nodiscard]] app::Category category() const { return category_; }
    [[nodiscard]] app::ColumnState& state() { return state_; }
    [[nodiscard]] float width() const { return width_; }
    [[nodiscard]] const std::vector<std::unique_ptr<ModuleRow>>& rows() const { return rows_; }

protected:
    void layout(ui::UiContext& ctx) override;
    void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;

private:
    [[nodiscard]] float contentTop() const;
    [[nodiscard]] float maxScroll() const;

    app::Category category_;
    app::ColumnState& state_;
    std::vector<std::unique_ptr<ModuleRow>> rows_;
    ui::Anim collapse_, scroll_;
    float width_ = 0, height_ = 0, headerHeight_ = 0;
    float contentHeight_ = 0, viewHeight_ = 0, maxHeight_ = 1e6f;
    float scrollStep_ = 40;
};

}  // namespace motchi::clickgui
