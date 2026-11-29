// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/model/fps_display.h"

#include <memory>

namespace motchi::app {

Module& registerFpsDisplay(ModuleRegistry& r) {
    using namespace fps_ids;
    Module& m = r.add(kModule, "FPS Display", "Show the host game's frame rate.", Category::Render);
    m.setEnabledByDefault(true).setHud();
    m.add<NumberSetting>(kScale, "Scale", "Size of the readout.", 2.0, 1.0, 4.0, 0.25, 2, "x");
    m.add<ColorSetting>(kTextColor, "Text color", "Colour of the readout.", Color::rgb(0x8B5CF6), false);
    m.add<BoolSetting>(kBackground, "Background", "Draw a backing plate behind the readout.", true);
    m.add<ChoiceSetting>(kPosition, "Position", "Screen corner for the readout.",
                         std::vector<std::string>{"Top Left", "Top Right", "Bottom Left", "Bottom Right"}, 0);
    return m;
}

std::unique_ptr<FpsDisplay> FpsDisplay::attach(ModuleRegistry& registry) {
    Module* m = registry.find(fps_ids::kModule);
    if (!m) return nullptr;
    return std::unique_ptr<FpsDisplay>(new FpsDisplay(*m));
}

std::string FpsDisplay::formatText(int fps, bool synthetic) {
    std::string s = std::to_string(fps < 0 ? 0 : fps) + " FPS";
    if (synthetic) s += " (synthetic)";
    return s;
}

std::optional<FpsHudModel> FpsDisplay::hud(uint64_t nowNs) const {
    if (!module_.enabled()) return std::nullopt;
    const FpsReading reading = sampler_.read(nowNs);
    if (!reading.visible) return std::nullopt;

    FpsHudModel out;
    out.text = formatText(reading.fps, reading.synthetic);
    out.synthetic = reading.synthetic;
    for (const auto& s : module_.settings()) {
        if (s->id() == fps_ids::kScale && s->kind() == SettingKind::Number) out.scale = static_cast<float>(static_cast<const NumberSetting&>(*s).value());
        else if (s->id() == fps_ids::kTextColor && s->kind() == SettingKind::Color) out.color = static_cast<const ColorSetting&>(*s).value();
        else if (s->id() == fps_ids::kBackground && s->kind() == SettingKind::Bool) out.background = static_cast<const BoolSetting&>(*s).value();
        else if (s->id() == fps_ids::kPosition && s->kind() == SettingKind::Choice) {
            const size_t i = static_cast<const ChoiceSetting&>(*s).index();
            out.corner = i <= 3 ? static_cast<HudCorner>(i) : HudCorner::TopLeft;
        }
    }
    return out;
}

}  // namespace motchi::app
