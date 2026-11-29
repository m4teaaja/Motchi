// Reference A: native/src/clickgui/module_row.cpp (SHA-256 d9395826032d70e199e73d2a18aaf0e7b6ff2ec91f5fa0a408b386f49bf33da0).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/clickgui/module_row.h"

#include <cmath>

#include "motchi/model/setting.h"
#include "motchi/ui/widgets/setting_factory.h"

namespace motchi::clickgui {

using namespace ui;

ModuleRow::ModuleRow(WidgetEnv& env, app::Module& module, WidgetBuildBudget& budget) : Widget(env.inv), module_(module) {
    hover_.bind(env.animator, env.inv, false, 20.0f);
    enabled_.bind(env.animator, env.inv, false, 16.0f);
    expand_.bind(env.animator, env.inv, false, 16.0f);
    filter_.bind(env.animator, env.inv, true, 18.0f);
    enabled_.snap(module.enabled() ? 1.0f : 0.0f);
    filter_.snap(1.0f);
    for (const auto& s : module.settings()) {
        if (!budget.reserveSetting(*s, conditional_)) {
            if (budget.remaining == 0) break;
            continue;
        }
        if (auto w = createSettingWidget(env, *s)) settings_.push_back(std::move(w));
    }
}

void ModuleRow::setFilter(std::string_view query) { filter_.setTarget(module_.matches(query) ? 1.0f : 0.0f); }

void ModuleRow::setExpanded(bool expanded) {
    if (settings_.empty()) return;
    expand_.setOpen(expanded);
    relayout();
}

float ModuleRow::layout(UiContext& ctx, float x, float y, float width) {
    const Metrics& m = ctx.m();
    const float f = filter_.value();
    if (f <= 0.0f) {
        rect_ = row_ = {x, y, width, 0};
        return 0;
    }
    row_ = {x, y, width, m.rowHeight};
    float total = m.rowHeight;
    if (expand_.showing()) {
        const float pad = 2 * m.scale;
        float sy = y + m.rowHeight + pad;
        settingsHeight_ = 0;
        for (auto& s : settings_) {
            const float h = s->layout(ctx, x + 1 * m.scale, sy, width - 2 * m.scale);
            sy += h;
            settingsHeight_ += h;
        }
        total += expand_.bodyHeight(settingsHeight_ + pad * 2);
    }
    rect_ = {x, y, width, std::round(total * easeOut(f))};
    return rect_.h;
}

void ModuleRow::paint(UiContext& ctx, gfx::DrawList& dl) {
    if (rect_.h < 0.5f || !dl.clip().intersects(rect_)) return;
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    enabled_.setTarget(module_.enabled() ? 1.0f : 0.0f);
    const float h = hover_.value(), e = module_.toggleable() ? enabled_.value() : 0.0f, x = expand_.progress();
    const bool clipped = filter_.value() < 1.0f;
    if (clipped) dl.pushClip(rect_);

    // Row background: disabled -> hover -> enabled gradient (with a restrained accent glow).
    if (e > 0.0f) dl.shadow(row_.inset(1 * m.scale), p.accentGlow.scaleAlpha(e * (0.7f + 0.3f * h)), m.rowRadius, 5 * m.scale);
    dl.rect(row_, mix(p.moduleDisabled, p.moduleHover, h), m.rowRadius, p.moduleHoverBorder.scaleAlpha(h * (1 - e)),
            m.border);
    if (e > 0.0f) {
        const Color a = mix(p.accent, p.accentLight, h * 0.6f).scaleAlpha(e);
        const Color b = mix(p.accentDeep, p.accent, h * 0.35f).scaleAlpha(e);
        dl.gradient(row_, a, b, false, m.rowRadius);
    }

    Color text = mix(p.textDisabled, p.textPrimary, h);
    if (!module_.toggleable()) text = mix(p.textPrimary, p.textHeader, h);
    text = mix(text, p.textActive, e);
    const float chevronW = settings_.empty() ? 0.0f : 12 * m.scale;
    drawText(ctx, dl, gfx::Font::Regular, m.fontModule,
             RectF{row_.x + 6 * m.scale, row_.y, row_.w - 12 * m.scale - chevronW, row_.h}, module_.name(), text);
    if (!settings_.empty()) {
        const Color c = mix(mix(p.textSecondary, p.textPrimary, h), p.textActive.scaleAlpha(0.8f), e);
        drawIcon(ctx, dl, x > 0.5f ? icons::ChevronDown : icons::ChevronRight, m.fontIcon * 0.8f,
                 RectF{row_.right() - chevronW - 3 * m.scale, row_.y, chevronW, row_.h}, c, x > 0.5f ? "v" : ">");
    }

    if (expand_.showing()) {
        const RectF area{rect_.x, row_.bottom(), rect_.w, rect_.bottom() - row_.bottom()};
        if (area.h >= 0.5f) {
            ClipScope clip(dl, area);
            // Thin accent guide on the left of the open settings.
            dl.gradient(RectF{area.x, area.y + 2 * m.scale, m.border, std::max(0.0f, area.h - 4 * m.scale)},
                        p.accent.scaleAlpha(0.7f * x), p.accent.scaleAlpha(0.0f), true);
            for (auto& s : settings_) s->paint(ctx, dl);
        }
    }
    if (clipped) dl.popClip();
}

Widget* ModuleRow::hitTest(Vec2 p) {
    if (!filteredIn() || !rect_.contains(p) || filter_.value() < 0.99f) return nullptr;
    if (row_.contains(p)) return this;
    if (expand_.interactive()) {
        for (auto& s : settings_)
            if (Widget* w = s->hitTest(p)) return w;
    }
    return nullptr;
}

bool ModuleRow::reaches(const Widget* w) const {
    if (!filteredIn()) return false;
    if (w == this) return true;
    if (!expand_.isOpen()) return false;
    for (const auto& s : settings_)
        if (s->reaches(w)) return true;
    return false;
}

bool ModuleRow::onMouseDown(UiContext&, const MouseEvent& e) {
    const bool chevron = !settings_.empty() && e.pos.x >= row_.right() - 16 * (row_.h / 18.0f);
    if (e.button == MouseButton::Right || (e.button == MouseButton::Left && (chevron || !module_.toggleable()))) {
        if (settings_.empty()) return true;
        setExpanded(!expand_.isOpen());  // reverses an animation in progress
        return true;
    }
    if (e.button == MouseButton::Left) {
        module_.toggle();
        repaint();
        return true;
    }
    return false;
}

}  // namespace motchi::clickgui
