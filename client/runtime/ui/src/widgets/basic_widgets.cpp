// Reference A: native/src/ui/widgets/basic_widgets.cpp (SHA-256 bc980558fed868c784980b5dffc10f6502ea3926d42f7a97b71550e64b206ac3).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/basic_widgets.h"

namespace motchi::ui {

// ---------------------------------------------------------------- checkbox

CheckboxWidget::CheckboxWidget(WidgetEnv& env, app::BoolSetting& s) : SettingWidget(env, &s), s_(s) {
    check_.bind(env.animator, env.inv, false, 22.0f);
    check_.snap(s.value() ? 1.0f : 0.0f);
}

float CheckboxWidget::measure(UiContext& ctx, float) { return ctx.m().checkboxHeight; }

void CheckboxWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    check_.setTarget(s_.value() ? 1.0f : 0.0f);
    const float h = hover_.value(), c = check_.value();
    const RectF r = content_;

    const float box = m.checkboxBox;
    const RectF boxRect{std::round(r.right() - box - m.padding * 0.5f), std::round(r.y + (r.h - box) * 0.5f), box,
                        box};
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, RectF{r.x + m.padding, r.y, boxRect.x - r.x - m.padding * 2, r.h},
             s_.name(), mix(p.textSecondary, p.textPrimary, h));

    dl.rect(boxRect, p.sliderBg, m.rowRadius, mix(p.moduleHoverBorder, p.accent, h * 0.5f), m.border);
    if (c > 0.0f) {
        dl.gradient(boxRect, p.accent.scaleAlpha(c), p.accentDeep.scaleAlpha(c), true, m.rowRadius,
                    p.accent.scaleAlpha(c), m.border);
        drawIcon(ctx, dl, icons::Check, m.fontIcon * 0.95f, boxRect, p.textActive.scaleAlpha(c), "x");
    }
}

bool CheckboxWidget::onMouseDown(UiContext&, const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    s_.set(!s_.value());
    repaint();
    return true;
}

// ---------------------------------------------------------------- keybind

KeybindWidget::KeybindWidget(WidgetEnv& env, app::KeybindSetting& s) : SettingWidget(env, &s), s_(s) {}

float KeybindWidget::measure(UiContext& ctx, float) {
    keyText_ = listening_ ? "..." : keyName(s_.key());
    keyTextWidth_ = ctx.text->measure(gfx::Font::SemiBold, ctx.m().fontSmall, keyText_);
    return ctx.m().checkboxHeight;
}

void KeybindWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const RectF r = content_;
    const float h = hover_.value();
    const float boxW = std::max(keyTextWidth_ + m.padding * 2.5f, 34 * m.scale);
    const float boxH = r.h - 5 * m.scale;
    const RectF box{std::round(r.right() - boxW - m.padding * 0.5f), std::round(r.y + (r.h - boxH) * 0.5f), boxW, boxH};
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, RectF{r.x + m.padding, r.y, box.x - r.x - m.padding * 2, r.h},
             s_.name(), mix(p.textSecondary, p.textPrimary, h));
    const Color border = listening_ ? p.accent : mix(p.panelBorder, p.moduleHoverBorder, h);
    dl.rect(box, listening_ ? p.moduleHover : p.sliderBg, m.rowRadius, border, m.border);
    drawText(ctx, dl, gfx::Font::SemiBold, m.fontSmall, box, keyText_,
             listening_ ? p.textActive : (s_.key() ? p.textPrimary : p.textDisabled), 0.5f);
}

bool KeybindWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button == MouseButton::Right) {
        s_.set(0);
        ctx.clearFocusIf(this);
        relayout();
        return true;
    }
    if (e.button != MouseButton::Left) return false;
    ctx.setFocus(listening_ ? nullptr : this);
    return true;
}

void KeybindWidget::onFocus(UiContext&, bool focused) {
    listening_ = focused;
    relayout();
}

bool KeybindWidget::onKey(UiContext& ctx, const KeyEvent& e) {
    if (!listening_) return false;
    if (e.repeat || e.key == keys::None) return true;
    if (e.key == keys::Escape) {
        // cancel, keep the previous binding
    } else if (e.key == keys::Backspace || e.key == keys::Delete) {
        s_.set(0);
    } else {
        s_.set(e.key);
    }
    ctx.setFocus(nullptr);
    return true;
}

// ---------------------------------------------------------------- action button

ActionWidget::ActionWidget(WidgetEnv& env, app::ActionSetting& s) : SettingWidget(env, &s), s_(s) {
    press_.bind(env.animator, env.inv, false, 10.0f);
}

float ActionWidget::measure(UiContext& ctx, float) { return ctx.m().checkboxHeight + 2 * ctx.m().scale; }

void ActionWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = hover_.value(), pr = press_.value();
    const RectF box = content_.inset(m.padding * 0.5f, 1.5f * m.scale);
    dl.rect(box, mix(mix(p.moduleDisabled, p.moduleHover, h), p.accentDeep, pr), m.rowRadius,
            mix(p.panelBorder, p.moduleHoverBorder, h), m.border);
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, box, s_.name(), mix(p.textSecondary, p.textPrimary, h), 0.5f);
}

bool ActionWidget::onMouseDown(UiContext&, const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    press_.snap(1.0f);
    press_.setTarget(0.0f);
    s_.run();
    return true;
}

// ---------------------------------------------------------------- icon button

IconButton::IconButton(Invalidation& inv, Animator& animator, uint32_t icon, std::string tooltip, std::string fallback,
                       std::function<void()> onClick)
    : Widget(inv), icon_(icon), tooltip_(std::move(tooltip)), fallback_(std::move(fallback)),
      onClick_(std::move(onClick)) {
    hover_.bind(animator, inv, false, 20.0f);
    press_.bind(animator, inv, false, 10.0f);
}

float IconButton::layout(UiContext&, float x, float y, float size) {
    rect_ = {x, y, size, size};
    return size;
}

void IconButton::paint(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = enabled_ ? hover_.value() : 0.0f, pr = press_.value();
    dl.rect(rect_, mix(mix(p.sliderBg, p.moduleHover, h), p.accentDeep, pr), m.rowRadius,
            mix(p.panelBorder, p.moduleHoverBorder, h), m.border);
    const Color c = !enabled_ ? p.textDisabled.scaleAlpha(0.5f) : mix(p.textSecondary, p.textActive, h);
    drawIcon(ctx, dl, icon_, m.fontIcon * 1.05f, rect_, c, fallback_);
}

bool IconButton::onMouseDown(UiContext&, const MouseEvent& e) {
    if (e.button != MouseButton::Left || !enabled_) return e.button == MouseButton::Left;
    press_.snap(1.0f);
    press_.setTarget(0.0f);
    if (onClick_) onClick_();
    return true;
}

void IconButton::setEnabled(bool e) {
    if (e == enabled_) return;
    enabled_ = e;
    repaint();
}

}  // namespace motchi::ui
