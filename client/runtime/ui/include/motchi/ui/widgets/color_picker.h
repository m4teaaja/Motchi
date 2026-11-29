// Reference A: native/src/ui/widgets/color_picker.h (SHA-256 e7b94a955095a767ef4ed362ae93345eaa9d1b5baa0e0a69e3193250a8bdf728).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"
#include "motchi/ui/widgets/text_field.h"

namespace motchi::ui {

// Inline colour picker: saturation/value field, hue bar, optional alpha bar and HEX input.
// The body is an Expander: it is clipped to its animated height (it never overlaps the next
// setting) and takes no input from the moment it starts closing.
class ColorPickerWidget final : public SettingWidget {
public:
    ColorPickerWidget(WidgetEnv& env, app::ColorSetting& s);

    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onMouseDrag(UiContext& ctx, Vec2 p) override;
    void onMouseUp(UiContext& ctx, const MouseEvent& e) override;
    void onCaptureLost(UiContext& ctx) override;
    bool onKey(UiContext& ctx, const KeyEvent& e) override;
    bool onChar(UiContext& ctx, uint32_t cp) override;
    void onFocus(UiContext& ctx, bool focused) override;
    void onFocusCancelled(UiContext& ctx) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

    void setOpen(UiContext& ctx, bool open);
    [[nodiscard]] bool isOpen() const { return open_.isOpen(); }
    [[nodiscard]] bool dragging() const { return drag_ != Drag::None; }
    // Layout introspection (tests): header row and the animated body area.
    [[nodiscard]] RectF headerRect() const { return header_; }
    [[nodiscard]] RectF bodyRect() const;
    [[nodiscard]] RectF svRect() const { return sv_; }
    [[nodiscard]] RectF hexRect() const { return hexBox_; }

protected:
    float measure(UiContext& ctx, float width) override;
    void place(UiContext& ctx) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    enum class Drag { None, SatVal, Hue, Alpha };
    void syncFromSetting();
    void applyHsv();
    void dragTo(Vec2 p);
    void commitHex();
    [[nodiscard]] float fullBodyHeight(const Metrics& m) const;

    app::ColorSetting& s_;
    Expander open_;
    Hsv hsv_;
    uint8_t alpha_ = 255;
    Color lastApplied_;
    Drag drag_ = Drag::None;
    RectF header_, sv_, hue_, alphaBar_, hexBox_;
    TextEdit hex_{9};
    float hexScroll_ = 0;
};

}  // namespace motchi::ui
