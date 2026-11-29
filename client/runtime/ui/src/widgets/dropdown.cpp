// Reference A: native/src/ui/widgets/dropdown.cpp (SHA-256 a31182aa15557e702f9cea3a57cd84a21978282098eba464aa7511f794db0739).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/dropdown.h"

#include <cmath>

namespace motchi::ui {

DropdownWidget::DropdownWidget(WidgetEnv& env, app::ChoiceSetting& s) : SettingWidget(env, &s), single_(&s) {
    open_.bind(env.animator, env.inv, false, 18.0f);
}

DropdownWidget::DropdownWidget(WidgetEnv& env, app::MultiChoiceSetting& s) : SettingWidget(env, &s), multi_(&s) {
    open_.bind(env.animator, env.inv, false, 18.0f);
}

size_t DropdownWidget::optionCount() const { return single_ ? single_->options().size() : multi_->options().size(); }
const std::string& DropdownWidget::option(size_t i) const {
    return single_ ? single_->options()[i] : multi_->options()[i];
}
bool DropdownWidget::isSelected(size_t i) const { return single_ ? single_->index() == i : multi_->selected(i); }

float DropdownWidget::measure(UiContext& ctx, float) {
    const Metrics& m = ctx.m();
    summary_ = single_ ? single_->current() : multi_->summary();
    const float listH = static_cast<float>(optionCount()) * m.optionRowHeight + m.padding * 0.5f;
    return m.dropdownRowHeight + open_.bodyHeight(listH);
}

RectF DropdownWidget::headerRect(const Metrics& m) const {
    return RectF{content_.x + m.padding * 0.5f, content_.y + 2 * m.scale, content_.w - m.padding,
                 m.dropdownRowHeight - 4 * m.scale};
}

int DropdownWidget::optionAt(Vec2 p, const Metrics& m) const {
    if (!open_.interactive()) return -1;  // inert while opening/closing
    const float top = content_.y + m.dropdownRowHeight;
    if (p.y < top || p.y >= std::min(content_.bottom(), rect_.bottom())) return -1;
    const int i = static_cast<int>((p.y - top) / m.optionRowHeight);
    return i >= 0 && static_cast<size_t>(i) < optionCount() ? i : -1;
}

void DropdownWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = headerHovered_ ? hover_.value() : 0.0f;
    const float o = open_.progress();
    const RectF header = headerRect(m);

    dl.rect(header, mix(p.sliderBg, p.moduleHover, std::max(h, o * 0.6f)), m.rowRadius,
            mix(p.panelBorder, p.moduleHoverBorder, std::max(h, o)), m.border);
    const float chevronW = 12 * m.scale;
    const RectF inner = header.inset(m.padding, 0);
    const float valueW = std::min(ctx.text->measure(gfx::Font::Regular, m.fontSetting, summary_), inner.w * 0.55f);
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting,
             RectF{inner.x, inner.y, inner.w - valueW - chevronW - m.padding, inner.h}, setting_->name(),
             mix(p.textSecondary, p.textPrimary, h));
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting,
             RectF{inner.right() - chevronW - valueW, inner.y, valueW, inner.h}, summary_, p.textPrimary, 1.0f);
    drawIcon(ctx, dl, o > 0.5f ? icons::ChevronUp : icons::ChevronDown, m.fontIcon * 0.85f,
             RectF{inner.right() - chevronW, inner.y, chevronW, inner.h}, mix(p.textSecondary, p.textPrimary, h),
             o > 0.5f ? "^" : "v");

    if (!open_.showing()) return;
    const float top = content_.y + m.dropdownRowHeight;
    const RectF listClip{content_.x, top, content_.w, std::min(content_.bottom(), rect_.bottom()) - top};
    if (listClip.h < 0.5f) return;
    ClipScope clip(dl, listClip);
    for (size_t i = 0; i < optionCount(); ++i) {
        const RectF row{header.x, top + static_cast<float>(i) * m.optionRowHeight, header.w, m.optionRowHeight};
        if (!row.intersects(dl.clip())) continue;
        const bool sel = isSelected(i);
        const bool hov = static_cast<int>(i) == hoverOption_;
        if (hov) dl.rect(row.inset(0, 1 * m.scale), p.moduleHover, m.rowRadius, p.moduleHoverBorder, m.border);
        const RectF text{row.x + m.padding * 2.0f, row.y, row.w - m.padding * 4 - 10 * m.scale, row.h};
        drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, text, option(i),
                 sel ? p.textActive : (hov ? p.textPrimary : p.textSecondary));
        if (sel) {
            const RectF mark{row.right() - m.padding - 10 * m.scale, row.y, 10 * m.scale, row.h};
            drawIcon(ctx, dl, icons::Check, m.fontIcon * 0.9f, mark, p.accentLight, "*");
            dl.rect(RectF{row.x + m.padding * 0.5f, row.y + row.h * 0.3f, 2 * m.scale, row.h * 0.4f}, p.accent,
                    1 * m.scale);
        }
    }
}

void DropdownWidget::onHover(UiContext&, bool h) {
    hover_.setTarget(h ? 1.0f : 0.0f);
    if (!h) {
        headerHovered_ = false;
        if (hoverOption_ != -1) {
            hoverOption_ = -1;
            repaint();
        }
    }
}

void DropdownWidget::onMouseMove(UiContext& ctx, Vec2 p) {
    const bool header = headerRect(ctx.m()).contains(p);
    const int opt = optionAt(p, ctx.m());
    if (header != headerHovered_ || opt != hoverOption_) {
        headerHovered_ = header;
        hoverOption_ = opt;
        repaint();
    }
}

bool DropdownWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    const Metrics& m = ctx.m();
    if (e.button != MouseButton::Left && e.button != MouseButton::Right) return false;
    if (headerRect(m).contains(e.pos) || e.pos.y < content_.y + m.dropdownRowHeight) {
        open_.toggle();  // reverses an animation in progress
        if (!open_.isOpen()) hoverOption_ = -1;
        relayout();
        return true;
    }
    const int opt = optionAt(e.pos, m);
    if (opt < 0 || e.button != MouseButton::Left) return true;
    if (single_) {
        single_->set(static_cast<size_t>(opt));
        open_.setOpen(false);
        hoverOption_ = -1;
    } else {
        multi_->toggle(static_cast<size_t>(opt));
    }
    relayout();
    return true;
}

}  // namespace motchi::ui
