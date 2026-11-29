#pragma once
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#ifndef S01_REFERENCE_A
#include "motchi/clickgui/click_gui.h"
#include "motchi/ui/widgets/color_picker.h"
#include "motchi/ui/widgets/dropdown.h"
#include "motchi/ui/widgets/setting_group.h"
#endif

namespace motchi::visual {

inline constexpr unsigned kCaptureWidth = 854;
inline constexpr unsigned kCaptureHeight = 480;
inline constexpr uint32_t kReferenceMagic = 0x41313053;  // S01A in little-endian

struct Fixture {
    ui::Theme theme;
    ui::Animator animator;
    ui::UiContext ctx;
    app::ModuleRegistry registry;
    app::GuiState state;
    std::unique_ptr<clickgui::ClickGui> gui;
    std::vector<ui::Layer*> layers;
    double now = 1000.0;

    Fixture(gfx::TextSystem& text, Vec2 viewport, float dpi) {
        using namespace app;
        auto& m = registry.add("showcase", "Showcase", "All visual controls.", Category::Combat);
        m.add<BoolSetting>("check", "Checkbox", "", true);
        m.add<NumberSetting>("slider", "Slider", "", 4.5, 0.0, 10.0, 0.1, 1);
        m.add<RangeSetting>("range", "Range", "", 2.0, 6.0, 0.0, 10.0, 0.5, 1);
        m.add<ChoiceSetting>("mode", "Mode", "", std::vector<std::string>{"Alpha", "Bravo"}, 0);
        m.add<MultiChoiceSetting>("flags", "Flags", "", std::vector<std::string>{"North", "East"}, 1);
        m.add<ColorSetting>("tint", "Tint", "", Color::rgb(0x5B2CEB, 200));
        m.add<TextSetting>("label", "Label", "", "Motchi", 24);
        auto& group = m.add<GroupSetting>("group", "Group", "", true);
        auto& nested = group.add<GroupSetting>("nested", "Nested", "", true);
        nested.add<BoolSetting>("child", "Child", "", false);
        m.add<KeybindSetting>("key", "Key", "", 0);
        m.add<ActionSetting>("action", "Action", "", [] {});
        auto& presets = registry.add("presets", "Presets", "", Category::Client).setToggleable(false);
        presets.add<PresetsSetting>("manager", "Presets", "");
        for (int i = 0; i < 18; ++i)
            registry.add("example" + std::to_string(i), "Example " + std::to_string(i), "", Category::World);
        registry.finalize();
        ctx.theme = &theme;
        ctx.text = &text;
        ctx.animator = &animator;
        ctx.now = now;
        animator.setClock(&ctx.now);
        gui = std::make_unique<clickgui::ClickGui>(ctx, animator, registry, nullptr, state);
#ifdef S01_REFERENCE_A
        // Pure positive-viewport expression from A OverlayHost::autoScale/finalScale.
        const float automatic = std::max(dpi, viewport.y / 1080.0f);
        const float fit = clickgui::ClickGui::fitScale(viewport.x);
        const float scale = std::clamp(std::round(std::min(automatic, fit) * 20.0f) / 20.0f, 0.5f, 4.0f);
#else
        const float scale = clickgui::ClickGui::finalScale(viewport, dpi, 1.0f);
#endif
        theme.configure(ui::kDefaultAccent, scale);
        gui->setViewport(viewport.x, viewport.y);
        gui->open();
    }

    void frame(double step) {
        now += step;
        layers.clear();
#ifdef S01_REFERENCE_A
        ctx.now = now;
        animator.advanceTo(now);
        gui->update();
        gui->appendLayers(layers);
        for (auto* layer : layers) layer->refresh(ctx);
#else
        const auto frame = gui->buildFrame(now);
        layers.assign(frame.layers.begin(), frame.layers.end());
#endif
    }

    void settle() {
        for (int i = 0; i < 90; ++i) frame(1.0 / 60.0);
    }

    void expand() {
        gui->panel(app::Category::Combat)->rows().front()->setExpanded(true);
        gui->panel(app::Category::Client)->rows().front()->setExpanded(true);
    }

    void expandControls() {
        for (const auto& setting : gui->panel(app::Category::Combat)->rows().front()->settings()) {
            if (auto* picker = dynamic_cast<ui::ColorPickerWidget*>(setting.get())) picker->setOpen(ctx, true);
            if (auto* dropdown = dynamic_cast<ui::DropdownWidget*>(setting.get())) {
                const auto r = dropdown->rect();
                dropdown->onMouseDown(ctx, {{r.x + r.w * 0.7f, r.y + 2 * theme.scale()}, ui::MouseButton::Left});
            }
        }
    }

    void settleCapture() {
        settle();
        expand();
        settle();
        expandControls();
        settle();
    }
};

}  // namespace motchi::visual
