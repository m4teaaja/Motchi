// Reference A: native/src/ui/widgets/text_field.h (SHA-256 c340b3599db0039a35151bfd77fe7220ffda8308fb87863b9fbf4c6941698bdc).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <functional>
#include <string>
#include <utility>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

// Single-line editing model (UTF-8, caret + selection, clipboard). No drawing, unit-testable.
class TextEdit {
public:
    explicit TextEdit(size_t maxChars = 64) : maxChars_(maxChars) {}

    [[nodiscard]] const std::string& text() const { return text_; }
    void setText(std::string_view t);
    [[nodiscard]] size_t caret() const { return caret_; }
    [[nodiscard]] bool hasSelection() const { return caret_ != anchor_; }
    [[nodiscard]] std::pair<size_t, size_t> selection() const;
    void setCaret(size_t byteIndex, bool select);
    void selectAll();

    // Returns true when the text changed.
    bool insert(std::string_view utf8);
    bool insertCodepoint(uint32_t cp);
    // Handles editing/navigation keys. `changed` reports text changes. Returns true if consumed.
    bool handleKey(const KeyEvent& e, bool& changed, Clipboard* clipboard = nullptr);

    std::function<bool(uint32_t)> accept;  // optional character filter
    double lastActivity = 0;

private:
    bool eraseSelection();
    [[nodiscard]] size_t wordLeft(size_t i) const;
    [[nodiscard]] size_t wordRight(size_t i) const;

    std::string text_;
    size_t caret_ = 0, anchor_ = 0;
    size_t maxChars_;
};

// Paints an edit box with text, placeholder, selection and a blinking caret (blink driven by
// UiContext timers, so a focused field costs two repaints per second instead of a render loop).
void paintTextEdit(UiContext& ctx, gfx::DrawList& dl, Invalidation& inv, TextEdit& edit, const RectF& box,
                   bool focused, float hover, std::string_view placeholder, float& scroll, bool framed = true);
// Byte index for a click at viewport x inside `box`.
size_t textEditHit(UiContext& ctx, const TextEdit& edit, const RectF& box, float scroll, float x);

class TextFieldWidget final : public SettingWidget {
public:
    TextFieldWidget(WidgetEnv& env, app::TextSetting& s);
    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onMouseDrag(UiContext& ctx, Vec2 p) override;
    bool onKey(UiContext& ctx, const KeyEvent& e) override;
    bool onChar(UiContext& ctx, uint32_t cp) override;
    void onFocus(UiContext& ctx, bool focused) override;
    void onFocusCancelled(UiContext& ctx) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    [[nodiscard]] RectF box(const Metrics& m) const;

    app::TextSetting& s_;
    TextEdit edit_;
    float scroll_ = 0;
};

}  // namespace motchi::ui
