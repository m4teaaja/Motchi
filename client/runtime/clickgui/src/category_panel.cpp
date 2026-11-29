// Reference A: native/src/clickgui/category_panel.cpp (SHA-256 269368189d3cfdfb036c093d69687b1038bef52df05f782eace6ad18b11bc984).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/clickgui/category_panel.h"

#include <algorithm>
#include <cmath>

#include "motchi/ui/widgets/setting_factory.h"

namespace motchi::clickgui {

using namespace ui;

CategoryPanel::CategoryPanel(Animator& animator, app::ConfigStore* config, app::ModuleRegistry& registry,
                             app::Category category, app::ColumnState& state, WidgetBuildBudget& budget)
    : category_(category), state_(state) {
    WidgetEnv env{inv, animator, config, &registry};
    for (const auto& module : registry.modules()) {
        if (module->category() != category) continue;
        if (!budget.reserveWidget()) break;
        rows_.push_back(std::make_unique<ModuleRow>(env, *module, budget));
    }
    collapse_.bind(animator, inv, true, 16.0f);
    collapse_.snap(state.collapsed ? 1.0f : 0.0f);
    scroll_.bind(animator, inv, true, 20.0f);
}

float CategoryPanel::contentTop() const { return headerHeight_ + 3 * (headerHeight_ / 24.0f); }

float CategoryPanel::maxScroll() const { return std::max(0.0f, contentHeight_ - viewHeight_); }

void CategoryPanel::setMaxHeight(float h) {
    if (std::fabs(h - maxHeight_) < 0.5f) return;
    maxHeight_ = h;
    inv.markLayout();
}

void CategoryPanel::layout(UiContext& ctx) {
    const Metrics& m = ctx.m();
    width_ = m.columnWidth;
    headerHeight_ = m.headerHeight;
    scrollStep_ = (m.rowHeight + m.rowSpacing) * 3;

    const float top = contentTop();
    const float inset = m.rowInset;
    const float bottomPad = m.rowInset + 1 * m.scale;
    // Row heights do not depend on position, so one pass at the current scroll offset is enough;
    // a second pass only happens when the content shrank below the scroll position.
    auto pass = [&](float scrolled) {
        float y = 0;
        bool first = true;
        for (auto& r : rows_) {
            if (!r->occupiesSpace()) {
                r->layout(ctx, inset, top + y - scrolled, width_ - inset * 2);
                continue;
            }
            if (!first) y += m.rowSpacing;
            first = false;
            y += r->layout(ctx, inset, top + y - scrolled, width_ - inset * 2);
        }
        return y;
    };
    float s = std::max(0.0f, scroll_.value());
    contentHeight_ = pass(s);
    viewHeight_ = std::max(0.0f, std::min(contentHeight_, maxHeight_ - top - bottomPad));
    if (scroll_.target() > maxScroll()) scroll_.setTarget(maxScroll());
    if (s > maxScroll()) {
        s = maxScroll();
        scroll_.snap(s);
        pass(s);
    }
    const float expanded = top + viewHeight_ + bottomPad;
    height_ = std::round(lerp(expanded, headerHeight_, easeOut(collapse_.value())));
}

void CategoryPanel::paint(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const RectF r{0, 0, width_, height_};
    const float c = collapse_.value();

    dl.shadow(r.translated({0, 2 * m.scale}), p.shadow, m.columnRadius, 9 * m.scale);
    dl.rect(r, p.panelBg, m.columnRadius, p.panelBorder, m.border);

    const RectF header{0, 0, width_, headerHeight_};
    drawText(ctx, dl, gfx::Font::SemiBold, m.fontHeader, RectF{8 * m.scale, 0, width_ - 30 * m.scale, headerHeight_},
             app::categoryName(category_), p.textHeader);
    const RectF chevron{width_ - 20 * m.scale, 0, 14 * m.scale, headerHeight_};
    drawIcon(ctx, dl, c > 0.5f ? icons::ChevronDown : icons::ChevronUp, m.fontIcon * 0.85f, chevron, p.textSecondary,
             c > 0.5f ? "v" : "^");

    // Accent hairline under the header, fading out towards both ends.
    const float hy = headerHeight_ - m.border;
    const float half = (width_ - 2 * m.columnRadius) * 0.5f;
    const Color hl = p.hairline.scaleAlpha(1.0f - 0.6f * c);
    dl.gradient(RectF{m.columnRadius, hy, half, m.border}, hl.withAlpha(0.0f), hl, false);
    dl.gradient(RectF{m.columnRadius + half, hy, half, m.border}, hl, hl.withAlpha(0.0f), false);

    if (height_ <= headerHeight_ + 0.5f) return;
    const RectF view{0, contentTop(), width_, std::max(0.0f, height_ - contentTop() - m.rowInset)};
    dl.pushClip(view);
    for (auto& row : rows_) {
        if (row->rect().bottom() < view.y) continue;
        if (row->rect().y > view.bottom()) break;  // rows are ordered top to bottom
        row->paint(ctx, dl);
    }
    dl.popClip();

    // Scrollbar thumb (only when content overflows).
    if (maxScroll() > 0.5f && viewHeight_ > 0) {
        const float trackH = view.h;
        const float thumbH = std::max(14 * m.scale, trackH * viewHeight_ / contentHeight_);
        const float t = std::clamp(scroll_.value() / maxScroll(), 0.0f, 1.0f);
        dl.rect(RectF{width_ - 2.5f * m.scale, view.y + (trackH - thumbH) * t, 1.5f * m.scale, thumbH},
                p.moduleHoverBorder, 1 * m.scale);
    }
}

Widget* CategoryPanel::hitTest(Vec2 local) {
    if (!localBounds().contains(local) || local.y < contentTop()) return nullptr;
    if (state_.collapsed || collapse_.value() > 0.01f) return nullptr;  // inert from the moment it collapses
    if (local.y > contentTop() + viewHeight_) return nullptr;
    for (auto& row : rows_)
        if (Widget* w = row->hitTest(local)) return w;
    return nullptr;
}

bool CategoryPanel::inCollapseButton(Vec2 local) const {
    return inHeader(local) && local.x >= width_ - 24 * (headerHeight_ / 24.0f);
}

void CategoryPanel::toggleCollapsed() {
    state_.collapsed = !state_.collapsed;
    collapse_.setTarget(state_.collapsed ? 1.0f : 0.0f);
    inv.markLayout();
}

bool CategoryPanel::scrollBy(float delta) {
    if (collapse_.value() > 0.01f || maxScroll() <= 0.0f) return false;
    const float target = std::clamp(scroll_.target() - delta * scrollStep_, 0.0f, maxScroll());
    if (target == scroll_.target()) return false;
    scroll_.setTarget(target);
    return true;
}

void CategoryPanel::setFilter(std::string_view query) {
    for (auto& r : rows_) r->setFilter(query);
    if (!query.empty()) scroll_.setTarget(0.0f);
    inv.markLayout();
}

void CategoryPanel::moduleChanged(const app::Module& module) {
    for (const auto& r : rows_) {
        if (&r->module() != &module) continue;
        if (r->hasConditionalSettings()) inv.markLayout();
        else inv.markPaint();
        return;
    }
}

bool CategoryPanel::reaches(const ui::Widget* w) const {
    if (state_.collapsed) return false;
    for (const auto& r : rows_)
        if (r->reaches(w)) return true;
    return false;
}

}  // namespace motchi::clickgui
