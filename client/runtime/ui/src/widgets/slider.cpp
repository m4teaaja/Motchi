// Reference A: native/src/ui/widgets/slider.cpp (SHA-256 899d1593d683b36bf85b2a356d402c4d267613347a0c51a309dadb43d63fd43d).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/slider.h"

#include <algorithm>
#include <cmath>

namespace motchi::ui {
namespace {
float fraction(double v, double min, double max) {
    return max > min ? static_cast<float>(std::clamp((v - min) / (max - min), 0.0, 1.0)) : 0.0f;
}
}  // namespace

SliderWidget::SliderWidget(WidgetEnv& env, app::NumberSetting& s) : SettingWidget(env, &s), number_(&s) {
    drag_.bind(env.animator, env.inv, false, 20.0f);
    lo_.bind(env.animator, env.inv, false, 26.0f);
    hi_.bind(env.animator, env.inv, false, 26.0f);
    lo_.snap(fraction(s.value(), s.min(), s.max()));
}

SliderWidget::SliderWidget(WidgetEnv& env, app::RangeSetting& s) : SettingWidget(env, &s), range_(&s) {
    drag_.bind(env.animator, env.inv, false, 20.0f);
    lo_.bind(env.animator, env.inv, false, 26.0f);
    hi_.bind(env.animator, env.inv, false, 26.0f);
    lo_.snap(fraction(s.low(), s.min(), s.max()));
    hi_.snap(fraction(s.high(), s.min(), s.max()));
}

double SliderWidget::min() const { return number_ ? number_->min() : range_->min(); }
double SliderWidget::max() const { return number_ ? number_->max() : range_->max(); }
double SliderWidget::displayed() const { return previewActive_ ? preview_ : number_->value(); }

float SliderWidget::measure(UiContext& ctx, float) {
    if (number_)
        valueText_ = number_->format(displayed());
    else
        valueText_ = range_->format(range_->low()) + " - " + range_->format(range_->high());
    return ctx.m().sliderHeight;
}

RectF SliderWidget::track(const Metrics& m) const {
    const float h = 5 * m.scale;
    const float inset = m.padding;
    return RectF{content_.x + inset, std::round(content_.y + 20 * m.scale), content_.w - inset * 2, h};
}

void SliderWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = std::max(hover_.value(), drag_.value());
    if (number_) {
        lo_.setTarget(fraction(displayed(), min(), max()));
    } else {
        lo_.setTarget(fraction(range_->low(), min(), max()));
        hi_.setTarget(fraction(range_->high(), min(), max()));
    }

    const RectF labelRow{content_.x + m.padding, content_.y + 3 * m.scale, content_.w - m.padding * 2, 13 * m.scale};
    const float valueW = ctx.text->measure(gfx::Font::Regular, m.fontSetting, valueText_);
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting,
             RectF{labelRow.x, labelRow.y, labelRow.w - valueW - m.padding, labelRow.h}, setting_->name(),
             mix(p.textSecondary, p.textPrimary, h));
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, labelRow, valueText_, mix(p.textSecondary, p.textActive, h),
             1.0f);

    const RectF t = track(m);
    dl.rect(t, p.sliderBg, t.h * 0.5f, mix(p.panelBorder, p.moduleHoverBorder, h), m.border);
    const float a = range_ ? lo_.value() : 0.0f;
    const float b = range_ ? hi_.value() : lo_.value();
    const RectF fill{t.x + t.w * a, t.y, std::max(t.w * (b - a), t.h), t.h};
    if (b > a || !range_) {
        dl.shadow(fill, p.accentGlow.scaleAlpha(0.4f + 0.6f * h), t.h * 0.5f, 3 * m.scale);
        dl.gradient(fill, p.accentDeep, p.accent, false, t.h * 0.5f);
    }
    const float knob = 8 * m.scale + 1.5f * m.scale * h;
    auto drawKnob = [&](float f) {
        const RectF k{std::round(t.x + t.w * f - knob * 0.5f), std::round(t.y + t.h * 0.5f - knob * 0.5f), knob, knob};
        dl.shadow(k, Color::rgb(0, 140), knob * 0.5f, 2 * m.scale);
        dl.rect(k, p.textActive, knob * 0.5f, p.accent, m.border);
    };
    if (range_) drawKnob(a);
    drawKnob(b);
}

double SliderWidget::valueAtScreenX(float x) const {
    const double f = dragW_ > 0 ? std::clamp((x - dragX0_) / dragW_, 0.0f, 1.0f) : 0.0;
    return min() + f * (max() - min());
}

void SliderWidget::apply(double v) {
    if (number_) {
        if (number_->commitsOnRelease()) {
            const double q = number_->quantize(v);
            if (previewActive_ && q == preview_) return;
            preview_ = q;
            previewActive_ = true;
        } else {
            number_->set(v);
        }
    } else if (dragHandle_ == 0) {
        range_->set(std::min(v, range_->high()), range_->high());
    } else {
        range_->set(range_->low(), std::max(v, range_->low()));
    }
    relayout();  // value text changes width
}

bool SliderWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    // Freeze the mapping: local -> screen offset of this layer right now.
    const RectF t = track(ctx.m());
    dragX0_ = t.x + (ctx.mouse.x - e.pos.x);
    dragW_ = std::max(t.w, 1.0f);
    const double v = valueAtScreenX(ctx.mouse.x);
    if (range_) {
        const double dl = std::fabs(v - range_->low()), dh = std::fabs(v - range_->high());
        dragHandle_ = (dl < dh || (dl == dh && v < range_->low())) ? 0 : 1;
    } else {
        dragHandle_ = 0;
    }
    ctx.capture(this, e.button);
    drag_.setTarget(1.0f);
    previewActive_ = false;
    apply(v);
    return true;
}

void SliderWidget::onMouseDrag(UiContext& ctx, Vec2) {
    if (dragHandle_ < 0) return;
    apply(valueAtScreenX(ctx.mouse.x));  // screen space: immune to the slider moving
}

void SliderWidget::endDrag(UiContext&) {
    dragHandle_ = -1;
    drag_.setTarget(0.0f);
    if (previewActive_) {
        previewActive_ = false;
        relayout();
    }
}

void SliderWidget::onMouseUp(UiContext& ctx, const MouseEvent&) {
    const bool commit = previewActive_ && number_;
    const double v = preview_;
    endDrag(ctx);
    if (commit) number_->set(v);  // may rescale the whole GUI: done after the drag has ended
}

void SliderWidget::onCaptureLost(UiContext& ctx) { endDrag(ctx); }  // a pending preview is discarded

}  // namespace motchi::ui
