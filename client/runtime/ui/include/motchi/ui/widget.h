// Reference A: native/src/ui/widget.h (SHA-256 6ea2576c760a0512410ef44f50553f91dc8bb5a3bc55a874540abef3b445b2db).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
// Retained widget framework. Separation of concerns:
//   layout()  - computes rects (only when a layer's layout is invalidated)
//   paint()   - emits primitives into the layer's cached DrawList (only when invalidated)
//   on*()     - input handling, routed by hit-testing the last layout
// Application state lives in app::Setting / app::Module; widgets only reference it.
#include <array>
#include <functional>
#include <string>
#include <string_view>

#include "motchi/core/geometry.h"
#include "motchi/gfx/draw_list.h"
#include "motchi/gfx/text_system.h"
#include "motchi/ui/animation.h"
#include "motchi/ui/input.h"
#include "motchi/ui/platform.h"
#include "motchi/ui/theme.h"

namespace motchi::app {
class Setting;
class ConfigStore;
class ModuleRegistry;
}  // namespace motchi::app

namespace motchi::ui {

class Widget;
class Layer;

struct UiContext {
    const Theme* theme = nullptr;
    gfx::TextSystem* text = nullptr;
    Animator* animator = nullptr;
    double now = 0;
    Clipboard* clipboard = nullptr;

    Widget* hovered = nullptr;
    Widget* focused = nullptr;   // keyboard focus
    Widget* captured = nullptr;  // mouse capture (drags); owned by `captureButton`
    MouseButton captureButton = MouseButton::Left;
    Layer* captureLayer = nullptr;  // layer the capture's local coordinates are relative to
    Vec2 mouse;                     // viewport coordinates of the cursor

    bool tooltipsEnabled = true;
    std::function<void(std::string_view title, std::string_view message)> notify;

    void setFocus(Widget* w);
    void cancelFocus();
    void clearFocusIf(Widget* w) {
        if (focused == w) setFocus(nullptr);
    }

    // Mouse capture: only the release of `button` ends it (see ClickGui).
    void capture(Widget* w, MouseButton button) {
        captured = w;
        captureButton = button;
        captureLayer = nullptr;
    }
    void releaseCapture(const Widget* w) {
        if (captured == w) {
            captured = nullptr;
            captureLayer = nullptr;
        }
    }
    // Ends the capture without a release: the widget is told (onCaptureLost) and discards
    // whatever the drag had not committed yet.
    void cancelCapture();

    // Deferred repaints (caret blink, tooltip delay) without continuous rendering.
    void repaintAt(double time, Invalidation& inv);
    void cancelRepaint(const Invalidation& inv);
    // Marks due timers' layers for repaint; returns the next pending time (0 if none).
    double runTimers();

    [[nodiscard]] const Palette& pal() const { return theme->pal(); }
    [[nodiscard]] const Metrics& m() const { return theme->m(); }

private:
    struct Timer {
        double at = 0;
        Invalidation* inv = nullptr;
    };
    std::array<Timer, 16> timers_{};
};

class Widget {
public:
    explicit Widget(Invalidation& inv) : inv_(&inv) {}
    virtual ~Widget() = default;
    Widget(const Widget&) = delete;
    Widget& operator=(const Widget&) = delete;

    // Positions the widget at (x, y) with the given width; returns the height it occupies.
    virtual float layout(UiContext& ctx, float x, float y, float width) = 0;
    virtual void paint(UiContext& ctx, gfx::DrawList& dl) = 0;
    virtual Widget* hitTest(Vec2 p) { return rect_.contains(p) ? this : nullptr; }

    virtual void onHover(UiContext&, bool) {}
    virtual void onMouseMove(UiContext&, Vec2) {}
    virtual bool onMouseDown(UiContext&, const MouseEvent&) { return false; }
    virtual void onMouseDrag(UiContext&, Vec2) {}
    virtual void onMouseUp(UiContext&, const MouseEvent&) {}
    virtual bool onKey(UiContext&, const KeyEvent&) { return false; }
    virtual bool onChar(UiContext&, uint32_t) { return false; }
    virtual void onFocus(UiContext&, bool) {}
    virtual void onFocusCancelled(UiContext& ctx) { onFocus(ctx, false); }
    virtual void discardDraft() {}  // Draft state that can outlive focus.
    // The capture ended without a release (focus loss, GUI closed, widget hidden).
    virtual void onCaptureLost(UiContext&) {}
    [[nodiscard]] virtual std::string_view tooltip() const { return {}; }
    // True when `w` is this widget, or a descendant that can currently receive input (not inside
    // a collapsed, filtered-out or hidden container). Used to drop focus/capture/hover on widgets
    // that disappeared.
    [[nodiscard]] virtual bool reaches(const Widget* w) const { return w == this; }

    [[nodiscard]] const RectF& rect() const { return rect_; }
    [[nodiscard]] Invalidation& invalidation() const { return *inv_; }

protected:
    [[nodiscard]] bool isHovered(const UiContext& ctx) const { return ctx.hovered == this; }
    [[nodiscard]] bool isFocused(const UiContext& ctx) const { return ctx.focused == this; }
    void repaint() { inv_->markPaint(); }
    void relayout() { inv_->markLayout(); }

    Invalidation* inv_;
    RectF rect_;
};

// A cached, independently positioned piece of UI (a column, the search bar, a HUD element).
// Its geometry is rebuilt only when invalidated; moving it only changes `offset`.
class Layer {
public:
    virtual ~Layer() = default;

    // Brings cached geometry up to date. Returns true when it was rebuilt.
    bool refresh(UiContext& ctx);
    [[nodiscard]] const gfx::DrawList& geometry() const { return cache_; }
    // True when the cached glyphs were built against an older glyph atlas (must not be drawn).
    [[nodiscard]] bool stale(const UiContext& ctx) const;
    [[nodiscard]] uint32_t atlasGeneration() const { return textGeneration_; }
    // Counts actual cache rebuilds for invalidation diagnostics.
    [[nodiscard]] uint32_t layoutCount() const { return layouts_; }
    [[nodiscard]] uint32_t paintCount() const { return paints_; }

    [[nodiscard]] virtual bool visible() const { return opacity > 0.002f; }
    [[nodiscard]] virtual RectF localBounds() const = 0;
    [[nodiscard]] RectF bounds() const { return localBounds().translated(offset); }
    virtual Widget* hitTest(Vec2 /*local*/) { return nullptr; }

    Vec2 offset;
    float opacity = 1.0f;
    Invalidation inv;

protected:
    virtual void layout(UiContext& ctx) = 0;
    virtual void paint(UiContext& ctx, gfx::DrawList& dl) = 0;

private:
    gfx::DrawList cache_;
    uint32_t textGeneration_ = 0;
    uint32_t colorRevision_ = 0;
    uint32_t metricsRevision_ = 0;
    uint32_t layouts_ = 0, paints_ = 0;
};

// Clips everything painted in its scope to `r` (intersected with the current clip).
class ClipScope {
public:
    ClipScope(gfx::DrawList& dl, const RectF& r) : dl_(dl) { dl_.pushClip(r); }
    ~ClipScope() { dl_.popClip(); }
    ClipScope(const ClipScope&) = delete;
    ClipScope& operator=(const ClipScope&) = delete;

private:
    gfx::DrawList& dl_;
};

// Reusable expand/collapse state for containers with an animated body (colour picker, dropdown,
// setting group, module settings). One rule set for all of them:
//   * the body occupies bodyHeight(full) and must be painted inside a ClipScope(bodyRect);
//   * the body takes input only while open *and* fully expanded: closing disables it at once;
//   * toggling mid-animation reverses smoothly from the current position.
class Expander {
public:
    void bind(Animator& animator, Invalidation& inv, bool open = false, float speed = 18.0f) {
        anim_.bind(animator, inv, true, speed);
        anim_.snap(open ? 1.0f : 0.0f);
    }
    void setOpen(bool open) { anim_.setTarget(open ? 1.0f : 0.0f); }
    void toggle() { setOpen(!isOpen()); }
    [[nodiscard]] bool isOpen() const { return anim_.target() > 0.5f; }
    [[nodiscard]] bool showing() const { return anim_.value() > 0.0f; }
    [[nodiscard]] bool interactive() const { return isOpen() && anim_.value() >= 0.99f; }
    [[nodiscard]] float progress() const { return anim_.value(); }
    [[nodiscard]] float bodyHeight(float full) const { return std::round(full * easeOut(anim_.value())); }
    [[nodiscard]] bool animating() const { return anim_.running(); }

private:
    Anim anim_;
};

// Shared environment handed to setting widgets when the GUI is built.
struct WidgetEnv {
    Invalidation& inv;
    Animator& animator;
    app::ConfigStore* config = nullptr;
    app::ModuleRegistry* registry = nullptr;
};

// Base for widgets bound to an app::Setting: handles animated conditional visibility.
class SettingWidget : public Widget {
public:
    SettingWidget(WidgetEnv& env, const app::Setting* setting);

    float layout(UiContext& ctx, float x, float y, float width) final;
    void paint(UiContext& ctx, gfx::DrawList& dl) final;
    Widget* hitTest(Vec2 p) override;
    [[nodiscard]] std::string_view tooltip() const override;
    [[nodiscard]] bool reaches(const Widget* w) const final;
    // False as soon as the setting's visibility condition turns false (before the animation).
    [[nodiscard]] bool interactive() const;
    [[nodiscard]] const app::Setting* setting() const { return setting_; }
    // Content rect from the last layout (full height, before the visibility animation clips it).
    [[nodiscard]] const RectF& content() const { return content_; }

protected:
    // Full (unclipped) height for the given width; place children relative to `content_`.
    virtual float measure(UiContext& ctx, float width) = 0;
    virtual void place(UiContext&) {}
    virtual void draw(UiContext& ctx, gfx::DrawList& dl) = 0;
    virtual Widget* hitChildren(Vec2) { return this; }
    [[nodiscard]] virtual bool reachChildren(const Widget*) const { return false; }

    const app::Setting* setting_;
    RectF content_;
    Anim visible_;
    Anim hover_;
};

// ---- shared drawing helpers ----------------------------------------------------------------
void drawText(UiContext& ctx, gfx::DrawList& dl, gfx::Font font, float px, const RectF& box, std::string_view text,
              Color color, float align = 0.0f /*0 left, 0.5 centre, 1 right*/);
// Draws an icon glyph (Segoe Fluent/MDL2) centred in `box`; falls back to `fallback` text.
void drawIcon(UiContext& ctx, gfx::DrawList& dl, uint32_t codepoint, float px, const RectF& box, Color color,
              std::string_view fallback = {});

namespace icons {
constexpr uint32_t ChevronDown = 0xE70D;
constexpr uint32_t ChevronUp = 0xE70E;
constexpr uint32_t ChevronRight = 0xE76C;
constexpr uint32_t Check = 0xE73E;
constexpr uint32_t Search = 0xE721;
constexpr uint32_t Cancel = 0xE711;
constexpr uint32_t Save = 0xE74E;
constexpr uint32_t Delete = 0xE74D;
constexpr uint32_t Download = 0xE896;
constexpr uint32_t Refresh = 0xE72C;
}  // namespace icons

}  // namespace motchi::ui
