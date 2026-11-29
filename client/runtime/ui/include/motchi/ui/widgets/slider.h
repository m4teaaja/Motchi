// Reference A: native/src/ui/widgets/slider.h (SHA-256 4b68ff049fc23ef2065ee5e817d545ab0e555ed4c69f9e00da2c21b3b3594fc1).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <string>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

// Single-value and range sliders share layout and painting; `range_` selects the mode.
//
// Dragging maps the cursor through the track's *screen-space* position captured when the drag
// started, so a drag stays stable even if the slider moves or resizes underneath the cursor
// (column moved, layout above changed, GUI scale changed). Settings marked commitOnRelease
// show a preview and are applied when the button is released.
class SliderWidget final : public SettingWidget {
public:
    SliderWidget(WidgetEnv& env, app::NumberSetting& s);
    SliderWidget(WidgetEnv& env, app::RangeSetting& s);

    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onMouseDrag(UiContext& ctx, Vec2 p) override;
    void onMouseUp(UiContext& ctx, const MouseEvent& e) override;
    void onCaptureLost(UiContext& ctx) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

    [[nodiscard]] bool dragging() const { return dragHandle_ >= 0; }
    // Value shown while a commit-on-release drag is in progress.
    [[nodiscard]] bool previewing() const { return previewActive_; }
    [[nodiscard]] double previewValue() const { return preview_; }
    [[nodiscard]] RectF trackRect(const Metrics& m) const { return track(m); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    [[nodiscard]] RectF track(const Metrics& m) const;
    [[nodiscard]] double valueAtScreenX(float x) const;
    [[nodiscard]] double min() const;
    [[nodiscard]] double max() const;
    [[nodiscard]] double displayed() const;
    void apply(double v);
    void endDrag(UiContext& ctx);

    app::NumberSetting* number_ = nullptr;
    app::RangeSetting* range_ = nullptr;
    int dragHandle_ = -1;  // 0 low / single, 1 high
    float dragX0_ = 0, dragW_ = 1;  // track in screen space, frozen at drag start
    bool previewActive_ = false;
    double preview_ = 0;
    Anim drag_, lo_, hi_;
    std::string valueText_;
};

}  // namespace motchi::ui
