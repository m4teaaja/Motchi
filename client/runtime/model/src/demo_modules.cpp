// Provenance: reference A native/src/app/demo_modules.cpp (SHA-256 ee473db7ffd0f6318d509e7c0f6ed0a89c28e8b738fa0762df6a8cebaca57489),
// adapted: include paths; the development 'perfMonitor' setting is removed (package instrumentation); the FPS Display
// module is registered; module IDs are validated. Other IDs, names and defaults are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/model/demo_modules.h"

#include <cstdio>
#include <string>
#include <vector>

#include "motchi/model/fps_display.h"

namespace motchi::app {

void registerModules(ModuleRegistry& r, const ClientActions& actions) {
    using C = Category;

    // ---- Combat: component showcase -------------------------------------------------------
    {
        Module& m = r.add("showcase", "Showcase", "One of every setting component.", C::Combat);
        m.add<BoolSetting>("toggle", "Checkbox", "A boolean setting.", true);
        m.add<NumberSetting>("slider", "Slider", "A numeric setting.", 4.5, 0.0, 10.0, 0.1, 1);
        m.add<RangeSetting>("range", "Range", "A two-handle range.", 2.0, 6.0, 0.0, 10.0, 0.5, 1);
        m.add<ChoiceSetting>("mode", "Dropdown", "Pick one option.",
                             std::vector<std::string>{"Alpha", "Bravo", "Charlie", "Delta"}, 0);
        m.add<MultiChoiceSetting>("flags", "Multi-select", "Pick any number of options.",
                                  std::vector<std::string>{"North", "East", "South", "West"}, 0b0101);
        m.add<ColorSetting>("color", "Color", "HSV picker with alpha and HEX input.", Color::rgb(0x5B2CEB, 200));
        m.add<TextSetting>("label", "Text", "Free text input.", "Motchi", 24, "Type here");
        auto& g = m.add<GroupSetting>("group", "Group", "Collapsible group of settings.");
        g.add<BoolSetting>("inner", "Nested checkbox", "Lives inside a group.", false);
        g.add<NumberSetting>("innerValue", "Nested slider", "Lives inside a group.", 50, 0, 100, 1, 0, "%");
    }
    {
        Module& m = r.add("sliders", "Sliders", "Integer, decimal, percent and range sliders.", C::Combat);
        m.add<NumberSetting>("count", "Count", "Integer slider.", 12, 0, 64, 1, 0);
        m.add<NumberSetting>("factor", "Factor", "Decimal slider.", 1.25, 0.05, 5.0, 0.05, 2, "x");
        m.add<NumberSetting>("opacity", "Opacity", "Percent slider.", 80, 0, 100, 1, 0, "%");
        m.add<RangeSetting>("distance", "Distance", "Range slider.", 3.0, 4.5, 0.0, 8.0, 0.1, 1, "m");
        m.add<RangeSetting>("delay", "Delay", "Range slider in milliseconds.", 40, 120, 0, 500, 5, 0, "ms");
    }
    r.add("toggleOnly", "Toggle Only", "A module without settings.", C::Combat);
    r.add("placeholderA", "Placeholder A", "Inert example module.", C::Combat);

    // ---- Movement: selection + conditional visibility ---------------------------------------
    {
        Module& m = r.add("selection", "Selection", "Dropdowns and multi-select lists.", C::Movement);
        m.add<ChoiceSetting>("style", "Style", "Single choice.",
                             std::vector<std::string>{"Normal", "Smooth", "Instant", "Custom"}, 1);
        m.add<MultiChoiceSetting>("targets", "Targets", "Multiple choice.",
                                  std::vector<std::string>{"Option 1", "Option 2", "Option 3", "Option 4", "Option 5"},
                                  0b00011);
        m.add<ChoiceSetting>("size", "Size", "Another dropdown.",
                             std::vector<std::string>{"Small", "Medium", "Large"}, 1);
    }
    {
        Module& m = r.add("conditional", "Conditional", "Settings that appear based on other settings.", C::Movement);
        auto& advanced = m.add<BoolSetting>("advanced", "Advanced", "Reveals the advanced group.", false);
        auto& mode = m.add<ChoiceSetting>("mode", "Mode", "Custom reveals extra settings.",
                                          std::vector<std::string>{"Preset", "Custom"}, 0);
        m.add<NumberSetting>("customValue", "Custom value", "Only visible in Custom mode.", 25, 0, 100, 1, 0)
            .visibleWhen([&mode] { return mode.is("Custom"); });
        m.add<TextSetting>("customLabel", "Custom label", "Only visible in Custom mode.", "", 20, "Optional")
            .visibleWhen([&mode] { return mode.is("Custom"); });
        auto& g = m.add<GroupSetting>("advancedGroup", "Advanced options", "Only visible when Advanced is on.", true);
        g.visibleWhen([&advanced] { return advanced.value(); });
        auto& precise = g.add<BoolSetting>("precise", "Precise", "Reveals a nested slider.", false);
        g.add<NumberSetting>("precision", "Precision", "Nested conditional slider.", 0.5, 0, 1, 0.01, 2)
            .visibleWhen([&precise] { return precise.value(); });
        auto& inner = g.add<GroupSetting>("nested", "Nested group", "A group inside a group.");
        inner.add<ColorSetting>("tint", "Tint", "Nested colour.", Color::rgb(0x3BA4F5), false);
        inner.add<ChoiceSetting>("curve", "Curve", "Nested dropdown.",
                                 std::vector<std::string>{"Linear", "Ease", "Spring"}, 1);
    }
    r.add("placeholderB", "Placeholder B", "Inert example module.", C::Movement);

    // ---- Render: FPS Display (host frame samples only), colours, groups, inputs -------------
    registerFpsDisplay(r);
    {
        Module& m = r.add("colors", "Colors", "Colour pickers with and without alpha.", C::Render);
        auto& rainbow = m.add<BoolSetting>("rainbow", "Rainbow", "Hides the primary colour when enabled.", false);
        m.add<ColorSetting>("primary", "Primary", "Opaque colour.", Color::rgb(0xE5484D), false)
            .visibleWhen([&rainbow] { return !rainbow.value(); });
        m.add<ColorSetting>("outline", "Outline", "Colour with alpha.", Color::rgb(0xF2EFFF, 220));
        m.add<ColorSetting>("fill", "Fill", "Colour with alpha.", Color::rgb(0x5B2CEB, 90));
    }
    {
        Module& m = r.add("inputs", "Inputs", "Text inputs and keybind selectors.", C::Render);
        m.add<TextSetting>("title", "Title", "Text input.", "Hello", 32, "Title");
        m.add<TextSetting>("format", "Format", "Text input with placeholder.", "", 32, "{name} - {value}");
        m.add<KeybindSetting>("secondary", "Secondary key", "Extra keybind selector.", 0);
    }
    r.add("placeholderC", "Placeholder C", "Inert example module.", C::Render);

    // ---- Player / World: plain lists (World overflows to demonstrate scrolling) -------------
    const char* greek[] = {"Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta"};
    for (const char* name : greek) {
        Module& m = r.add(std::string("player") + name, name, "Inert example module.", C::Player);
        m.add<BoolSetting>("option", "Option", "Example checkbox.", false);
    }
    for (int i = 1; i <= 18; ++i) {
        char id[24], name[24];
        std::snprintf(id, sizeof id, "example%02d", i);
        std::snprintf(name, sizeof name, "Example %02d", i);
        Module& m = r.add(id, name, "Inert example module (scroll demo).", C::World);
        if (i % 3 == 0) m.add<NumberSetting>("value", "Value", "Example slider.", i, 0, 50, 1, 0);
    }

    // ---- Client: configuration of the GUI itself --------------------------------------------
    {
        using namespace client_ids;
        Module& m = r.add(kClickGui, "Click GUI", "Appearance and behaviour of this interface.", C::Client);
        m.setToggleable(false);
        m.add<ColorSetting>(kAccent, "Accent", "Accent colour; all highlight colours derive from it.",
                            Color::rgb(0x5B2CEB), false);
        // Applied on release: changing the scale moves the slider itself.
        m.add<NumberSetting>(kScale, "GUI scale",
                             "Multiplier on top of automatic DPI/resolution scaling. The value in brackets is the "
                             "scale actually used when the screen is too narrow for it.",
                             1.0, 0.5, 2.0, 0.05, 2, "x")
            .commitOnRelease();
        m.add<NumberSetting>(kBackdrop, "Backdrop", "How much the game is darkened while the GUI is open.", 45, 0, 90,
                             1, 0, "%");
        m.add<NumberSetting>(kAnimSpeed, "Animation speed", "0 disables animations.", 1.0, 0.0, 2.0, 0.1, 1, "x");
        m.add<NumberSetting>(kFpsLimit, "Overlay FPS limit", "Upper bound for overlay redraws while animating.", 144,
                             30, 360, 1, 0);
        m.add<BoolSetting>(kTooltips, "Tooltips", "Show descriptions on hover.", true);
        m.add<ActionSetting>("resetLayout", "Reset layout", "Move all columns back to their default positions.",
                             actions.resetLayout);
    }
    {
        using namespace client_ids;
        Module& m = r.add(kNotifications, "Notifications", "Toast notifications.", C::Client);
        m.setToggleable(false);
        auto& enabled = m.add<BoolSetting>(kNotifyEnabled, "Enabled", "Show notifications.", true);
        m.add<BoolSetting>(kNotifyToggles, "Module toggles", "Notify when a keybind toggles a module.", true)
            .visibleWhen([&enabled] { return enabled.value(); });
        m.add<NumberSetting>(kNotifyDuration, "Duration", "Seconds a notification stays visible.", 2.5, 1.0, 8.0, 0.5,
                             1, "s")
            .visibleWhen([&enabled] { return enabled.value(); });
        m.add<ActionSetting>("test", "Send test", "Shows an example notification.", actions.sendTestNotification);
    }
    {
        Module& m = r.add("presets", "Presets", "Save and load module configurations.", C::Client);
        m.setToggleable(false);
        m.add<PresetsSetting>("manager", "Presets", "Preset management.");
    }

    r.finalize();
}

}  // namespace motchi::app
