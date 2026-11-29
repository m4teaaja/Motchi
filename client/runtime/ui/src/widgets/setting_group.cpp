// Reference A: native/src/ui/widgets/setting_group.cpp (SHA-256 8a3fbe200a406694aedaf14d8c26caa6fbac188fd66c8ad210cb38c804ec13d8).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/setting_group.h"

#include <cmath>

#include "motchi/ui/widgets/setting_factory.h"

namespace motchi::ui {

SettingGroupWidget::SettingGroupWidget(WidgetEnv& env, app::GroupSetting& s) : SettingWidget(env, &s), s_(s) {
    open_.bind(env.animator, env.inv, s.expandedByDefault(), 18.0f);
    for (const auto& child : s.children())
        if (auto w = createSettingWidget(env, *child)) children_.push_back(std::move(w));
}

void SettingGroupWidget::discardDraft() {
    for (auto& child : children_) child->discardDraft();
}

void SettingGroupWidget::setOpen(bool open) {
    open_.setOpen(open);
    relayout();
}

float SettingGroupWidget::measure(UiContext& ctx, float width) {
    const Metrics& m = ctx.m();
    float y = content_.y + m.checkboxHeight;
    const float x = content_.x + m.groupIndent;
    const float w = width - m.groupIndent;
    childrenHeight_ = 0;
    for (auto& c : children_) {
        const float h = c->layout(ctx, x, y, w);
        y += h;
        childrenHeight_ += h;
    }
    return m.checkboxHeight + open_.bodyHeight(childrenHeight_);
}

void SettingGroupWidget::place(UiContext&) {}

void SettingGroupWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = hover_.value(), o = open_.progress();
    const RectF header{content_.x, content_.y, content_.w, m.checkboxHeight};
    const float iconW = 10 * m.scale;
    drawIcon(ctx, dl, o > 0.5f ? icons::ChevronDown : icons::ChevronRight, m.fontIcon * 0.8f,
             RectF{header.x + m.padding * 0.5f, header.y, iconW, header.h}, mix(p.textSecondary, p.accentLight, o),
             o > 0.5f ? "v" : ">");
    drawText(ctx, dl, gfx::Font::SemiBold, m.fontSetting,
             RectF{header.x + m.padding + iconW, header.y, header.w - iconW - m.padding * 2, header.h}, s_.name(),
             mix(p.textPrimary, p.textHeader, h));
    if (!open_.showing()) return;
    const RectF body{content_.x, header.bottom(), content_.w,
                     std::min(content_.bottom(), rect_.bottom()) - header.bottom()};
    if (body.h < 0.5f) return;
    ClipScope clip(dl, body);
    // Indent guide.
    dl.rect(RectF{content_.x + m.groupIndent * 0.5f, body.y + 1 * m.scale, m.border, std::max(0.0f, body.h - 3 * m.scale)},
            mix(p.panelBorder, p.moduleHoverBorder, o));
    for (auto& c : children_) c->paint(ctx, dl);
}

Widget* SettingGroupWidget::hitChildren(Vec2 p) {
    if (open_.interactive()) {
        for (auto& c : children_)
            if (Widget* w = c->hitTest(p)) return w;
    }
    return this;
}

bool SettingGroupWidget::reachChildren(const Widget* w) const {
    if (!open_.isOpen()) return false;
    for (const auto& c : children_)
        if (c->reaches(w)) return true;
    return false;
}

bool SettingGroupWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button != MouseButton::Left && e.button != MouseButton::Right) return false;
    if (e.pos.y >= content_.y + ctx.m().checkboxHeight) return true;  // click on the indent area
    setOpen(!open_.isOpen());
    return true;
}

}  // namespace motchi::ui
