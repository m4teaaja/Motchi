// Reference A: native/src/ui/widgets/text_field.cpp (SHA-256 bb5d5d772b6c550df2970273664dedba0169cfaacd61f692f7c31db25f32893b).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/text_field.h"

#include <algorithm>
#include <cmath>

#include "motchi/core/utf8.h"

namespace motchi::ui {
namespace {
constexpr double kBlinkPeriod = 0.53;
bool isWordChar(char c) {
    return static_cast<unsigned char>(c) >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '_';
}
}  // namespace

// ---------------------------------------------------------------- TextEdit

void TextEdit::setText(std::string_view t) {
    text_.clear();
    size_t count = 0;
    for (size_t i = 0; i < t.size() && count < maxChars_; ++count) {
        const size_t start = i;
        const uint32_t cp = utf::next(t, i);
        if (cp < 0x20) continue;
        text_.append(t.substr(start, i - start));
    }
    caret_ = anchor_ = text_.size();
}

std::pair<size_t, size_t> TextEdit::selection() const { return {std::min(caret_, anchor_), std::max(caret_, anchor_)}; }

void TextEdit::setCaret(size_t i, bool select) {
    caret_ = std::min(i, text_.size());
    if (!select) anchor_ = caret_;
}

void TextEdit::selectAll() {
    anchor_ = 0;
    caret_ = text_.size();
}

bool TextEdit::eraseSelection() {
    if (!hasSelection()) return false;
    auto [a, b] = selection();
    text_.erase(a, b - a);
    caret_ = anchor_ = a;
    return true;
}

bool TextEdit::insert(std::string_view utf8) {
    bool changed = eraseSelection();
    size_t count = utf::codepointCount(text_);
    std::string add;
    for (size_t i = 0; i < utf8.size() && count < maxChars_;) {
        const size_t start = i;
        const uint32_t cp = utf::next(utf8, i);
        if (cp < 0x20 || cp == 0x7F || (accept && !accept(cp))) continue;
        add.append(utf8.substr(start, i - start));
        ++count;
    }
    if (add.empty()) return changed;
    text_.insert(caret_, add);
    caret_ += add.size();
    anchor_ = caret_;
    return true;
}

bool TextEdit::insertCodepoint(uint32_t cp) {
    if (!utf::isValidScalar(cp)) return false;
    std::string s;
    utf::appendUtf8(s, cp);
    return insert(s);
}

size_t TextEdit::wordLeft(size_t i) const {
    while (i > 0 && !isWordChar(text_[i - 1])) i = utf::prevBoundary(text_, i);
    while (i > 0 && isWordChar(text_[i - 1])) i = utf::prevBoundary(text_, i);
    return i;
}

size_t TextEdit::wordRight(size_t i) const {
    while (i < text_.size() && !isWordChar(text_[i])) i = utf::nextBoundary(text_, i);
    while (i < text_.size() && isWordChar(text_[i])) i = utf::nextBoundary(text_, i);
    return i;
}

bool TextEdit::handleKey(const KeyEvent& e, bool& changed, Clipboard* clipboard) {
    changed = false;
    const bool shift = e.shift(), ctrl = e.ctrl();
    switch (e.key) {
        case keys::Left:
            if (hasSelection() && !shift) setCaret(selection().first, false);
            else setCaret(ctrl ? wordLeft(caret_) : utf::prevBoundary(text_, caret_), shift);
            return true;
        case keys::Right:
            if (hasSelection() && !shift) setCaret(selection().second, false);
            else setCaret(ctrl ? wordRight(caret_) : utf::nextBoundary(text_, caret_), shift);
            return true;
        case keys::Home: setCaret(0, shift); return true;
        case keys::End: setCaret(text_.size(), shift); return true;
        case keys::Backspace:
            if (eraseSelection()) {
                changed = true;
            } else if (caret_ > 0) {
                const size_t from = ctrl ? wordLeft(caret_) : utf::prevBoundary(text_, caret_);
                text_.erase(from, caret_ - from);
                caret_ = anchor_ = from;
                changed = true;
            }
            return true;
        case keys::Delete:
            if (eraseSelection()) {
                changed = true;
            } else if (caret_ < text_.size()) {
                const size_t to = ctrl ? wordRight(caret_) : utf::nextBoundary(text_, caret_);
                text_.erase(caret_, to - caret_);
                changed = true;
            }
            return true;
        default: break;
    }
    if (ctrl) {
        if (e.key == keys::A) {
            selectAll();
            return true;
        }
        if (e.key == keys::C || e.key == keys::X) {
            if (hasSelection()) {
                auto [a, b] = selection();
                const bool copied = clipboard && clipboard->writeText(std::string_view(text_).substr(a, b - a));
                if (copied && e.key == keys::X) changed = eraseSelection();
            }
            return true;
        }
        if (e.key == keys::V) {
            if (clipboard) {
                char buffer[Clipboard::kMaxBytes];
                const auto text = clipboard->readText(buffer);
                if (!text.empty()) changed = insert(text);
            }
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- painting

void paintTextEdit(UiContext& ctx, gfx::DrawList& dl, Invalidation& inv, TextEdit& edit, const RectF& box,
                   bool focused, float hover, std::string_view placeholder, float& scroll, bool framed) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const float px = m.fontSetting;
    if (framed) {
        const Color border = focused ? p.accent.scaleAlpha(0.85f) : mix(p.panelBorder, p.moduleHoverBorder, hover);
        dl.rect(box, focused ? p.moduleDisabled : p.sliderBg, m.rowRadius, border, m.border);
    }

    const RectF inner = box.inset(m.padding, 0);
    const std::string& t = edit.text();
    const float caretX = ctx.text->measure(gfx::Font::Regular, px, std::string_view(t).substr(0, edit.caret()));
    // Keep the caret visible by scrolling the text horizontally.
    if (caretX - scroll > inner.w - 2) scroll = caretX - inner.w + 2;
    if (caretX - scroll < 0) scroll = caretX;
    if (scroll < 0) scroll = 0;

    dl.pushClip(inner.inset(0, -1));
    const float baseline = ctx.text->centeredBaseline(gfx::Font::Regular, px, inner.y, inner.h);
    if (t.empty() && !placeholder.empty()) {
        ctx.text->draw(dl, gfx::Font::Regular, px, inner.x, baseline, placeholder, p.textDisabled.scaleAlpha(0.7f),
                       inner.w);
    }
    if (focused && edit.hasSelection()) {
        auto [a, b] = edit.selection();
        const float x0 = ctx.text->measure(gfx::Font::Regular, px, std::string_view(t).substr(0, a));
        const float x1 = ctx.text->measure(gfx::Font::Regular, px, std::string_view(t).substr(0, b));
        dl.rect(RectF{inner.x + x0 - scroll, inner.y + 3 * m.scale, x1 - x0, inner.h - 6 * m.scale}, p.selection);
    }
    ctx.text->draw(dl, gfx::Font::Regular, px, inner.x - scroll, baseline, t, focused ? p.textActive : p.textPrimary);
    if (focused) {
        const double phase = std::fmod(ctx.now - edit.lastActivity, kBlinkPeriod * 2);
        if (phase < kBlinkPeriod)
            dl.rect(RectF{std::round(inner.x + caretX - scroll), inner.y + 3.5f * m.scale, std::max(1.0f, m.scale),
                          inner.h - 7 * m.scale},
                    p.accentLight);
        const double next = ctx.now + (phase < kBlinkPeriod ? kBlinkPeriod - phase : kBlinkPeriod * 2 - phase);
        ctx.repaintAt(next, inv);
    }
    dl.popClip();
}

size_t textEditHit(UiContext& ctx, const TextEdit& edit, const RectF& box, float scroll, float x) {
    const RectF inner = box.inset(ctx.m().padding, 0);
    return ctx.text->hitTest(gfx::Font::Regular, ctx.m().fontSetting, edit.text(), x - inner.x + scroll);
}

// ---------------------------------------------------------------- setting widget

TextFieldWidget::TextFieldWidget(WidgetEnv& env, app::TextSetting& s)
    : SettingWidget(env, &s), s_(s), edit_(s.maxLength()) {
    edit_.setText(s.value());
}

float TextFieldWidget::measure(UiContext& ctx, float) {
    if (edit_.text() != s_.value() && !isFocused(ctx)) edit_.setText(s_.value());
    return ctx.m().checkboxHeight + 3 * ctx.m().scale;
}

RectF TextFieldWidget::box(const Metrics& m) const {
    const float w = std::round(content_.w * 0.58f);
    return RectF{content_.right() - w - m.padding * 0.5f, content_.y + 2 * m.scale, w, content_.h - 4 * m.scale};
}

void TextFieldWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const RectF b = box(m);
    drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, RectF{content_.x + m.padding, content_.y, b.x - content_.x - m.padding * 2, content_.h},
             s_.name(), mix(ctx.pal().textSecondary, ctx.pal().textPrimary, hover_.value()));
    paintTextEdit(ctx, dl, *inv_, edit_, b, isFocused(ctx), hover_.value(), s_.placeholder(), scroll_);
}

bool TextFieldWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    ctx.setFocus(this);
    edit_.setCaret(textEditHit(ctx, edit_, box(ctx.m()), scroll_, e.pos.x), (e.mods & mods::Shift) != 0);
    edit_.lastActivity = ctx.now;
    ctx.capture(this, e.button);  // drag-select
    repaint();
    return true;
}

void TextFieldWidget::onMouseDrag(UiContext& ctx, Vec2 p) {
    edit_.setCaret(textEditHit(ctx, edit_, box(ctx.m()), scroll_, p.x), true);
    repaint();
}

bool TextFieldWidget::onKey(UiContext& ctx, const KeyEvent& e) {
    if (e.key == keys::Return || e.key == keys::KpEnter || e.key == keys::Escape || e.key == keys::Tab) {
        ctx.setFocus(nullptr);
        return true;
    }
    bool changed = false;
    if (!edit_.handleKey(e, changed, ctx.clipboard)) return false;
    edit_.lastActivity = ctx.now;
    if (changed) s_.set(edit_.text());
    repaint();
    return true;
}

bool TextFieldWidget::onChar(UiContext& ctx, uint32_t cp) {
    if (edit_.insertCodepoint(cp)) s_.set(edit_.text());
    edit_.lastActivity = ctx.now;
    repaint();
    return true;
}

void TextFieldWidget::onFocus(UiContext& ctx, bool focused) {
    if (focused) {
        edit_.lastActivity = ctx.now;
    } else {
        edit_.setCaret(edit_.caret(), false);
        if (edit_.text() != s_.value()) s_.set(edit_.text());
    }
    repaint();
}

void TextFieldWidget::onFocusCancelled(UiContext&) {
    edit_.setText(s_.value());
    repaint();
}

}  // namespace motchi::ui
