// Reference A: native/src/ui/widgets/setting_group.h (SHA-256 c5b95edbc83099db408a04e61aefa83f0621cd326dcbaa60646153bd7714ec2f).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <memory>
#include <vector>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

// Collapsible, nestable group of settings with an indent guide.
class SettingGroupWidget final : public SettingWidget {
public:
    SettingGroupWidget(WidgetEnv& env, app::GroupSetting& s);

    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

    void setOpen(bool open);
    void discardDraft() override;
    [[nodiscard]] bool isOpen() const { return open_.isOpen(); }
    [[nodiscard]] const std::vector<std::unique_ptr<SettingWidget>>& children() const { return children_; }

protected:
    float measure(UiContext& ctx, float width) override;
    void place(UiContext& ctx) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;
    Widget* hitChildren(Vec2 p) override;
    [[nodiscard]] bool reachChildren(const Widget* w) const override;

private:
    app::GroupSetting& s_;
    std::vector<std::unique_ptr<SettingWidget>> children_;
    Expander open_;
    float childrenHeight_ = 0;
};

}  // namespace motchi::ui
