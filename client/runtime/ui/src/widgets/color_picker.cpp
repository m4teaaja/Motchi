// Reference A: native/src/ui/widgets/color_picker.cpp (SHA-256 ea6ecefca0fa5af98fe0222c4b3a14e4e14dc54172c339f31f9701a33d778634).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/color_picker.h"

#include <algorithm>
#include <cmath>

namespace motchi::ui {

ColorPickerWidget::ColorPickerWidget(WidgetEnv& env, app::ColorSetting& s) : SettingWidget(env, &s), s_(s) {
    open_.bind(env.animator, env.inv, false, 18.0f);
    hex_.accept = [](uint32_t cp) {
        return cp == '#' || (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'f') || (cp >= 'A' && cp <= 'F');
    };
    syncFromSetting();
}

void ColorPickerWidget::syncFromSetting() {
    const Color c = s_.value();
    const Hsv h = toHsv(c);
    // Keep hue/saturation when the colour is grey/black, where they are undefined.
    if (h.s > 0.0f && h.v > 0.0f) hsv_.h = h.h;
    if (h.v > 0.0f) hsv_.s = h.s;
    hsv_.v = h.v;
    alpha_ = c.a;
    lastApplied_ = c;
    hex_.setText(toHex(c, s_.hasAlpha()));
}

void ColorPickerWidget::applyHsv() {
    const Color c = fromHsv(hsv_, s_.hasAlpha() ? alpha_ : 255);
    lastApplied_ = c;
    s_.set(c);
    hex_.setText(toHex(c, s_.hasAlpha()));
    repaint();
}

float ColorPickerWidget::fullBodyHeight(const Metrics& m) const {
    const float gap = 5 * m.scale;
    float body = m.padding + m.pickerHeight + gap + m.pickerBar;
    if (s_.hasAlpha()) body += gap + m.pickerBar;
    return body + gap + m.checkboxHeight + m.padding;
}

float ColorPickerWidget::measure(UiContext& ctx, float) {
    if (!(s_.value() == lastApplied_)) syncFromSetting();
    const Metrics& m = ctx.m();
    return m.checkboxHeight + open_.bodyHeight(fullBodyHeight(m));
}

RectF ColorPickerWidget::bodyRect() const {
    // Below the header, down to the *animated* bottom of the widget.
    const float top = header_.bottom();
    return RectF{content_.x, top, content_.w, std::max(0.0f, std::min(content_.bottom(), rect_.bottom()) - top)};
}

void ColorPickerWidget::place(UiContext& ctx) {
    // Body geometry is laid out at full size; painting clips it to the animated height.
    const Metrics& m = ctx.m();
    const float gap = 5 * m.scale;
    const float x = content_.x + m.padding, w = content_.w - m.padding * 2;
    header_ = {content_.x, content_.y, content_.w, m.checkboxHeight};
    float y = content_.y + m.checkboxHeight + m.padding;
    sv_ = {x, y, w, m.pickerHeight};
    y += m.pickerHeight + gap;
    hue_ = {x, y, w, m.pickerBar};
    y += m.pickerBar;
    if (s_.hasAlpha()) {
        y += gap;
        alphaBar_ = {x, y, w, m.pickerBar};
        y += m.pickerBar;
    } else {
        alphaBar_ = {};
    }
    y += gap;
    hexBox_ = {x, y, w, m.checkboxHeight};
}

void ColorPickerWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = hover_.value();
    const Color c = s_.value();

    const float swW = 18 * m.scale, swH = 10 * m.scale;
    const RectF sw{std::round(header_.right() - swW - m.padding * 0.5f), std::round(header_.y + (header_.h - swH) * 0.5f),
                   swW, swH};
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting,
             RectF{header_.x + m.padding, header_.y, sw.x - header_.x - m.padding * 2, header_.h}, s_.name(),
             mix(p.textSecondary, p.textPrimary, h));
    if (c.a < 255) dl.checker(sw, m.rowRadius, 3 * m.scale, Color::rgb(0x5A5A5E), Color::rgb(0x2A2A2E));
    dl.rect(sw, c, m.rowRadius, mix(p.panelBorder, p.moduleHoverBorder, h), m.border);

    const RectF body = bodyRect();
    if (!open_.showing() || body.h < 0.5f) return;
    // Everything below the header - field, bars, all cursors and the HEX input - lives inside
    // the animated body clip.
    ClipScope clip(dl, body);
    const float r = m.rowRadius;
    dl.satVal(sv_, hsv_.h / 360.0f, r);
    dl.rect(sv_, Color::transparent(), r, p.panelBorder, m.border);
    const float cs = 7 * m.scale;
    const Vec2 svc{sv_.x + sv_.w * hsv_.s, sv_.y + sv_.h * (1.0f - hsv_.v)};
    dl.rect(RectF{svc.x - cs * 0.5f, svc.y - cs * 0.5f, cs, cs}, fromHsv(hsv_), cs * 0.5f, Color::rgb(0xFFFFFF),
            1.5f * m.scale);

    auto barCursor = [&](const RectF& bar, float f) {
        const float w = 4 * m.scale;
        dl.rect(RectF{std::round(bar.x + bar.w * f - w * 0.5f), bar.y - 1.5f * m.scale, w, bar.h + 3 * m.scale},
                p.textActive, 1.5f * m.scale, Color::rgb(0, 160), m.border);
    };
    dl.hueBar(hue_, hue_.h * 0.5f);
    barCursor(hue_, hsv_.h / 360.0f);
    if (s_.hasAlpha()) {
        dl.checker(alphaBar_, alphaBar_.h * 0.5f, 3 * m.scale, Color::rgb(0x5A5A5E), Color::rgb(0x2A2A2E));
        const Color opaque = fromHsv(hsv_);
        dl.gradient(alphaBar_, opaque.withAlpha(0.0f), opaque, false, alphaBar_.h * 0.5f);
        barCursor(alphaBar_, alpha_ / 255.0f);
    }
    paintTextEdit(ctx, dl, *inv_, hex_, hexBox_, isFocused(ctx), h, "#RRGGBB", hexScroll_);
}

void ColorPickerWidget::setOpen(UiContext& ctx, bool open) {
    if (open == open_.isOpen()) return;
    open_.setOpen(open);
    if (!open) {
        // Closing starts: the body stops taking input immediately.
        if (drag_ != Drag::None) {
            drag_ = Drag::None;
            ctx.releaseCapture(this);
        }
        ctx.clearFocusIf(this);  // commits the HEX field
    }
    relayout();
}

void ColorPickerWidget::dragTo(Vec2 p) {
    switch (drag_) {
        case Drag::SatVal:
            hsv_.s = std::clamp((p.x - sv_.x) / std::max(sv_.w, 1.0f), 0.0f, 1.0f);
            hsv_.v = 1.0f - std::clamp((p.y - sv_.y) / std::max(sv_.h, 1.0f), 0.0f, 1.0f);
            break;
        case Drag::Hue: hsv_.h = std::clamp((p.x - hue_.x) / std::max(hue_.w, 1.0f), 0.0f, 0.9999f) * 360.0f; break;
        case Drag::Alpha:
            alpha_ = static_cast<uint8_t>(
                std::lround(std::clamp((p.x - alphaBar_.x) / std::max(alphaBar_.w, 1.0f), 0.0f, 1.0f) * 255.0f));
            break;
        case Drag::None: return;
    }
    applyHsv();
}

bool ColorPickerWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button != MouseButton::Left && e.button != MouseButton::Right) return false;
    if (header_.contains(e.pos)) {
        setOpen(ctx, !open_.isOpen());  // also reverses an animation in progress
        return true;
    }
    // The body is inert while opening, closing or closed.
    if (e.button != MouseButton::Left || !open_.interactive() || !bodyRect().contains(e.pos)) return true;
    if (hexBox_.contains(e.pos)) {
        ctx.setFocus(this);
        hex_.setCaret(textEditHit(ctx, hex_, hexBox_, hexScroll_, e.pos.x), false);
        hex_.lastActivity = ctx.now;
        repaint();
        return true;
    }
    const RectF grow = sv_.inset(-4 * ctx.m().scale);
    if (grow.contains(e.pos)) drag_ = Drag::SatVal;
    else if (hue_.inset(0, -4 * ctx.m().scale).contains(e.pos)) drag_ = Drag::Hue;
    else if (s_.hasAlpha() && alphaBar_.inset(0, -4 * ctx.m().scale).contains(e.pos)) drag_ = Drag::Alpha;
    if (drag_ != Drag::None) {
        ctx.clearFocusIf(this);
        ctx.capture(this, e.button);
        dragTo(e.pos);
    }
    return true;
}

void ColorPickerWidget::onMouseDrag(UiContext&, Vec2 p) {
    if (open_.isOpen()) dragTo(p);
}

void ColorPickerWidget::onMouseUp(UiContext&, const MouseEvent&) { drag_ = Drag::None; }

void ColorPickerWidget::onCaptureLost(UiContext& ctx) {
    drag_ = Drag::None;
    if (ctx.focused == this) ctx.cancelFocus();
}

void ColorPickerWidget::commitHex() {
    std::string t = hex_.text();
    if (!t.empty() && t[0] != '#') t.insert(t.begin(), '#');
    if (auto c = parseHex(t)) {
        if (!s_.hasAlpha()) c->a = 255;
        s_.set(*c);
        syncFromSetting();
    } else {
        hex_.setText(toHex(s_.value(), s_.hasAlpha()));  // revert invalid input
    }
    repaint();
}

bool ColorPickerWidget::onKey(UiContext& ctx, const KeyEvent& e) {
    if (e.key == keys::Return || e.key == keys::KpEnter || e.key == keys::Escape || e.key == keys::Tab) {
        ctx.setFocus(nullptr);
        return true;
    }
    bool changed = false;
    const bool used = hex_.handleKey(e, changed, ctx.clipboard);
    hex_.lastActivity = ctx.now;
    repaint();
    return used;
}

bool ColorPickerWidget::onChar(UiContext& ctx, uint32_t cp) {
    hex_.insertCodepoint(cp);
    hex_.lastActivity = ctx.now;
    repaint();
    return true;
}

void ColorPickerWidget::onFocus(UiContext&, bool focused) {
    if (!focused) commitHex();
    else hex_.selectAll();
    repaint();
}

void ColorPickerWidget::onFocusCancelled(UiContext&) {
    syncFromSetting();
    repaint();
}

}  // namespace motchi::ui
