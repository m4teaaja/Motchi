// Reference A: native/src/clickgui/click_gui.h (SHA-256 3562d8a654040138fefd5191f0734cbb043ee78e23c751f4b81d6c022c392d91).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <bitset>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "motchi/config/config_store.h"
#include "motchi/model/module_registry.h"
#include "motchi/clickgui/category_panel.h"
#include "motchi/clickgui/search_bar.h"
#include "motchi/ui/widget.h"

namespace motchi::clickgui {

// Full-viewport darkening behind the GUI.
class BackdropLayer final : public ui::Layer {
public:
    [[nodiscard]] RectF localBounds() const override { return {0, 0, size.x, size.y}; }
    Vec2 size;
    float strength = 0.45f;

protected:
    void layout(ui::UiContext&) override {}
    void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;
};

class TooltipLayer final : public ui::Layer {
public:
    explicit TooltipLayer(ui::Animator& animator);
    [[nodiscard]] RectF localBounds() const override { return {0, 0, width_, height_}; }
    void show(std::string_view text);
    void hide();
    [[nodiscard]] bool shown() const { return shown_; }

protected:
    void layout(ui::UiContext& ctx) override;
    void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;

private:
    std::string text_;
    bool shown_ = false;
    float width_ = 0, height_ = 0;
};

// Orchestrates the Click GUI: column placement, drag/collapse, z-order, input routing,
// search filtering, tooltips and the open/close transition.
//
// Input state rules:
//   * a mouse capture (widget drag or column drag) belongs to the button that started it; only
//     that button's release ends it, other presses are ignored while it lasts;
//   * cancelInteractions() discards pending edits (focus/capture loss or overflow).
//     close() applies normal blur and cancels pending drags.
//   * focus, capture and hover are dropped as soon as their widget becomes unreachable
//     (collapsed, filtered out, hidden by a condition, preset load).
class ClickGui {
public:
    ClickGui(ui::UiContext& ctx, ui::Animator& animator, app::ModuleRegistry& registry, app::ConfigStore* config,
             app::GuiState& state);
    ~ClickGui();

    // Viewport in physical pixels; the theme's scale must already be configured.
    void setViewport(float width, float height);
    void setBackdropStrength(float s);
    // Largest scale at which the default column row fits the viewport width.
    [[nodiscard]] static float fitScale(float viewportWidth);
    [[nodiscard]] static float finalScale(Vec2 viewport, float dpiScale, float user, bool* limited = nullptr);

    void open();
    void close();
    [[nodiscard]] bool isOpen() const { return open_; }
    // A widget has the focus and takes keys and characters (text field, search, key binding listening).
    [[nodiscard]] bool wantsKeys() const { return open_ && ctx_.focused != nullptr; }
    [[nodiscard]] bool visible() const { return open_ || openAnim_.value() > 0.002f; }

    void update();  // tooltip timing and interaction validation; call once per rendered frame
    void appendLayers(std::vector<ui::Layer*>& out);
    [[nodiscard]] bool takeFrameRequest();

    struct Frame {
        std::span<ui::Layer* const> layers;
        double nextFrameAt = 0;
        bool fullViewport = false;
    };
    // UI owner thread. Layer pointers are borrowed until the next frame or input mutation.
    // The consumer skips stale layers and can retry this call at the same time after an atlas reset.
    [[nodiscard]] Frame buildFrame(double now);
    // The caller validates the batch, capture epoch and surface before admission and maps x/y
    // to physical pixels. Returns one Runtime V1 disposition. All methods are owner-thread only.
    [[nodiscard]] uint8_t routeInput(const motchi_rt_input_event& event, std::optional<Vec2> pixels, double now);

    void mouseMove(Vec2 p);
    void mouseButton(ui::MouseButton b, bool down, Vec2 p, uint16_t mods);
    void scroll(const ui::WheelEvent& event);
    void key(const ui::KeyEvent& e);
    void character(uint32_t cp);
    // Discards pending edits and ends drags. Consumed makes retain ownership until break.
    void cancelInteractions();
    // Drops focus/capture/hover of widgets that can no longer take input.
    void validateInteraction();
    [[nodiscard]] bool interactionActive() const { return ctx_.captured != nullptr || dragging_ != nullptr; }

    // A setting or module state changed (module null: many changed, e.g. preset/config load).
    void onSettingChanged(const app::Module* module);
    // Key (SDL scancode) that closes the GUI when nothing has keyboard focus.
    void setCloseKey(int key) { closeKey_ = key; }

    [[nodiscard]] bool takeCloseRequest();
    [[nodiscard]] bool takeStateDirty();
    void resetLayout();
    void invalidateAll();

    // Category and search access for composition.
    [[nodiscard]] const std::vector<std::unique_ptr<CategoryPanel>>& panels() const { return panels_; }
    [[nodiscard]] CategoryPanel* panel(app::Category c) const { return panels_[static_cast<size_t>(c)].get(); }
    [[nodiscard]] SearchBar& search() { return search_; }
    [[nodiscard]] Vec2 panelPosition(app::Category c) const { return basePos_[static_cast<size_t>(c)]; }

private:
    struct Hit {
        ui::Layer* layer = nullptr;
        CategoryPanel* panel = nullptr;
        ui::Widget* widget = nullptr;
        Vec2 local;
    };
    Hit hitAt(Vec2 p);
    void placeColumns();
    void updateOffsets();
    void setHovered(ui::Widget* w);
    void bringToFront(CategoryPanel* p);
    void endColumnDrag();
    void clearInteractions(bool discardEdits);
    [[nodiscard]] bool reachable(const ui::Widget* w) const;
    [[nodiscard]] Vec2 clampPanel(Vec2 pos, const CategoryPanel& p) const;

    ui::UiContext& ctx_;
    ui::Animator& animator_;
    std::vector<std::unique_ptr<CategoryPanel>> panels_;
    std::vector<Vec2> basePos_;
    std::vector<CategoryPanel*> zOrder_;
    std::vector<ui::Layer*> frameLayers_;
    SearchBar search_;
    BackdropLayer backdrop_;
    TooltipLayer tooltip_;
    ui::Invalidation guiInv_;  // sink for the open animation (it only drives offsets/opacity)
    ui::Anim openAnim_;

    Vec2 viewport_;
    bool open_ = false;
    bool closeRequested_ = false;
    bool stateDirty_ = false;
    bool frameRequested_ = false;
    bool mouseDown_ = false;
    // These fixed slots cover all admitted codes. Saturation cannot evict a pending
    // break. Invalid codes pass through and duplicate makes retain ownership.
    std::bitset<256> ownedKeys_;
    std::bitset<256> activeKeys_;  // Only makes since the last clear can generate UI repeats.
    std::bitset<1 + MOTCHI_RT_MAX_MOUSE_BUTTON> ownedButtons_;
    std::bitset<1 + MOTCHI_RT_MAX_MOUSE_BUTTON> activeButtons_;
    int closeKey_ = 0;

    CategoryPanel* dragging_ = nullptr;  // column drag, owned by the left button
    Vec2 dragGrab_;
    double hoverSince_ = 0;
};

}  // namespace motchi::clickgui
