// Reference A: native/src/clickgui/search_bar.cpp (SHA-256 4e7cb668f64fe11da9a7accd5bb667faefca067db4d193b5a72068d122df5390).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/clickgui/search_bar.h"

namespace motchi::clickgui {

using namespace ui;

SearchBar::SearchBar(Animator& animator) : field_(*this, animator) {}

void SearchBar::layout(UiContext& ctx) {
    width_ = ctx.m().searchWidth;
    height_ = ctx.m().searchHeight;
    field_.layout(ctx, 0, 0, width_);
}

void SearchBar::paint(UiContext& ctx, gfx::DrawList& dl) { field_.paint(ctx, dl); }

Widget* SearchBar::hitTest(Vec2 local) { return field_.hitTest(local); }

void SearchBar::clear() {
    if (field_.edit.text().empty()) return;
    field_.edit.setText("");
    inv.markPaint();
    if (onChanged) onChanged(field_.edit.text());
}

SearchBar::Field::Field(SearchBar& owner, Animator& animator) : Widget(owner.inv), owner_(owner) {
    hover.bind(animator, owner.inv, false, 20.0f);
    focus.bind(animator, owner.inv, false, 18.0f);
}

float SearchBar::Field::layout(UiContext& ctx, float x, float y, float width) {
    rect_ = {x, y, width, ctx.m().searchHeight};
    return rect_.h;
}

RectF SearchBar::Field::editBox(const Metrics& m) const {
    const float icon = 18 * m.scale;
    return RectF{rect_.x + icon, rect_.y, rect_.w - icon - 4 * m.scale, rect_.h};
}

void SearchBar::Field::paint(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float h = hover.value(), f = focus.value();
    dl.shadow(rect_.translated({0, 2 * m.scale}), p.shadow, m.columnRadius, 9 * m.scale);
    if (f > 0.0f) dl.shadow(rect_, p.accentGlow.scaleAlpha(f * 0.6f), m.columnRadius, 4 * m.scale);
    dl.rect(rect_, p.panelBg, m.columnRadius, mix(mix(p.panelBorder, p.moduleHoverBorder, h), p.accent, f * 0.8f),
            m.border);
    drawIcon(ctx, dl, icons::Search, m.fontIcon, RectF{rect_.x + 2 * m.scale, rect_.y, 16 * m.scale, rect_.h},
             mix(p.textSecondary, p.accentLight, f), "?");

    const bool focused = ctx.focused == this;
    paintTextEdit(ctx, dl, owner_.inv, edit, editBox(m), focused, 0, focused ? "Type to filter" : "Search modules", scroll,
                  /*framed=*/false);
}

bool SearchBar::Field::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button == MouseButton::Right) {
        owner_.clear();
        return true;
    }
    if (e.button != MouseButton::Left) return false;
    ctx.setFocus(this);
    edit.setCaret(textEditHit(ctx, edit, editBox(ctx.m()), scroll, e.pos.x), false);
    edit.lastActivity = ctx.now;
    ctx.capture(this, e.button);  // drag-select
    repaint();
    return true;
}

void SearchBar::Field::onMouseDrag(UiContext& ctx, Vec2 p) {
    edit.setCaret(textEditHit(ctx, edit, editBox(ctx.m()), scroll, p.x), true);
    repaint();
}

void SearchBar::Field::changed() {
    repaint();
    if (owner_.onChanged) owner_.onChanged(edit.text());
}

bool SearchBar::Field::onKey(UiContext& ctx, const KeyEvent& e) {
    if (e.key == keys::Escape) {
        if (!edit.text().empty()) {
            edit.setText("");
            changed();
        }
        ctx.setFocus(nullptr);
        return true;
    }
    if (e.key == keys::Return || e.key == keys::KpEnter || e.key == keys::Tab) {
        ctx.setFocus(nullptr);
        return true;
    }
    bool didChange = false;
    const bool used = edit.handleKey(e, didChange, ctx.clipboard);
    edit.lastActivity = ctx.now;
    if (didChange) changed();
    else repaint();
    return used;
}

bool SearchBar::Field::onChar(UiContext& ctx, uint32_t cp) {
    edit.lastActivity = ctx.now;
    if (edit.insertCodepoint(cp)) changed();
    return true;
}

void SearchBar::Field::onFocus(UiContext& ctx, bool focused) {
    focus.setTarget(focused ? 1.0f : 0.0f);
    if (focused) edit.lastActivity = ctx.now;
    repaint();
}

void SearchBar::Field::onFocusCancelled(UiContext& ctx) {
    edit.setCaret(edit.caret(), false);
    onFocus(ctx, false);
}

}  // namespace motchi::clickgui
