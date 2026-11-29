// Reference A: native/src/ui/widget.cpp (SHA-256 a0a7c8ed474bb9fb01e9222a2f6473eb79ddbd8f8ef470a699f7c6fb05cb2d1a).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widget.h"

#include "motchi/model/setting.h"
#include "motchi/core/utf8.h"

namespace motchi::ui {

void UiContext::setFocus(Widget* w) {
    if (focused == w) return;
    Widget* old = focused;
    focused = w;
    if (old) cancelRepaint(old->invalidation());
    if (old) old->onFocus(*this, false);
    if (w) w->onFocus(*this, true);
}

void UiContext::cancelFocus() {
    Widget* old = focused;
    focused = nullptr;
    if (!old) return;
    cancelRepaint(old->invalidation());
    old->onFocusCancelled(*this);
}

void UiContext::cancelCapture() {
    Widget* w = captured;
    captured = nullptr;
    captureLayer = nullptr;
    if (w) w->onCaptureLost(*this);
}

void UiContext::repaintAt(double time, Invalidation& inv) {
    Timer* freeSlot = nullptr;
    for (Timer& t : timers_) {
        if (t.inv == &inv) {  // one pending timer per layer; keep the earliest
            if (time < t.at) t.at = time;
            return;
        }
        if (!t.inv && !freeSlot) freeSlot = &t;
    }
    if (freeSlot) *freeSlot = Timer{time, &inv};
}

void UiContext::cancelRepaint(const Invalidation& inv) {
    for (Timer& t : timers_)
        if (t.inv == &inv) t = Timer{};
}

double UiContext::runTimers() {
    double next = 0;
    for (Timer& t : timers_) {
        if (!t.inv) continue;
        if (t.at <= now) {
            t.inv->markPaint();
            t = Timer{};
        } else if (next == 0 || t.at < next) {
            next = t.at;
        }
    }
    return next;
}

bool Layer::refresh(UiContext& ctx) {
    // Metrics change geometry (layout); colours and glyph atlas resets only change the paint.
    if (ctx.theme->metricsRevision() != metricsRevision_) inv.markLayout();
    if (ctx.theme->colorRevision() != colorRevision_) inv.markPaint();
    if (ctx.text->generation() != textGeneration_) inv.markPaint();
    if (inv.layout) {
        inv.layout = false;
        inv.paint = true;
        metricsRevision_ = ctx.theme->metricsRevision();
        ++layouts_;
        layout(ctx);
    }
    if (!inv.paint) return false;
    inv.paint = false;
    colorRevision_ = ctx.theme->colorRevision();
    textGeneration_ = ctx.text->generation();
    ++paints_;
    cache_.clear();
    paint(ctx, cache_);
    // The glyph atlas was reset while painting: glyphs emitted earlier are stale, repaint again.
    if (ctx.text->generation() != textGeneration_) inv.markPaint();
    return true;
}

bool Layer::stale(const UiContext& ctx) const { return textGeneration_ != ctx.text->generation(); }

SettingWidget::SettingWidget(WidgetEnv& env, const app::Setting* setting) : Widget(env.inv), setting_(setting) {
    visible_.bind(env.animator, env.inv, true, 18.0f);
    visible_.snap(!setting_ || setting_->visible() ? 1.0f : 0.0f);
    hover_.bind(env.animator, env.inv, false, 20.0f);
}

float SettingWidget::layout(UiContext& ctx, float x, float y, float width) {
    visible_.setTarget(!setting_ || setting_->visible() ? 1.0f : 0.0f);
    const float vis = visible_.value();
    if (vis <= 0.0f) {
        rect_ = {x, y, width, 0};
        content_ = rect_;
        return 0;
    }
    content_ = {x, y, width, 0};  // position is known before measuring, so containers can lay out children
    content_.h = measure(ctx, width);
    const float full = content_.h;
    place(ctx);
    rect_ = {x, y, width, std::round(full * easeOut(vis))};
    return rect_.h;
}

void SettingWidget::paint(UiContext& ctx, gfx::DrawList& dl) {
    if (rect_.h < 0.5f || !dl.clip().intersects(rect_)) return;
    const bool clipped = rect_.h + 0.5f < content_.h;
    if (clipped) dl.pushClip(rect_);
    draw(ctx, dl);
    if (clipped) dl.popClip();
}

bool SettingWidget::interactive() const { return !setting_ || setting_->visible(); }

Widget* SettingWidget::hitTest(Vec2 p) {
    // No input while hidden or animating in/out.
    if (!interactive() || !rect_.contains(p) || rect_.h + 0.5f < content_.h) return nullptr;
    return hitChildren(p);
}

bool SettingWidget::reaches(const Widget* w) const {
    if (!interactive()) return false;
    return w == this || reachChildren(w);
}

std::string_view SettingWidget::tooltip() const { return setting_ ? std::string_view(setting_->description()) : ""; }

void drawText(UiContext& ctx, gfx::DrawList& dl, gfx::Font font, float px, const RectF& box, std::string_view text,
              Color color, float align) {
    float x = box.x;
    if (align > 0.0f) {
        const float w = ctx.text->measure(font, px, text);
        x = box.x + std::max(0.0f, box.w - w) * align;
    }
    const float baseline = ctx.text->centeredBaseline(font, px, box.y, box.h);
    ctx.text->draw(dl, font, px, x, baseline, text, color, box.w);
}

void drawIcon(UiContext& ctx, gfx::DrawList& dl, uint32_t codepoint, float px, const RectF& box, Color color,
              std::string_view fallback) {
    if (!ctx.text->hasIcons()) {
        if (!fallback.empty()) drawText(ctx, dl, gfx::Font::SemiBold, px * 1.1f, box, fallback, color, 0.5f);
        return;
    }
    std::string s;
    utf::appendUtf8(s, codepoint);
    const float w = ctx.text->measure(gfx::Font::Icons, px, s);
    const float x = std::round(box.x + (box.w - w) * 0.5f);
    const float baseline = std::round(box.y + (box.h + px) * 0.5f);
    ctx.text->draw(dl, gfx::Font::Icons, px, x, baseline, s, color);
}

}  // namespace motchi::ui
