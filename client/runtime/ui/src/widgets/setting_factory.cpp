// Reference A: native/src/ui/widgets/setting_factory.cpp (SHA-256 f31aa233e08902154348a468884a5e51499650c698fdd5eaa9518bf977037e4e).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/setting_factory.h"

#include "motchi/ui/widgets/basic_widgets.h"
#include "motchi/ui/widgets/color_picker.h"
#include "motchi/ui/widgets/dropdown.h"
#include "motchi/ui/widgets/preset_bar.h"
#include "motchi/ui/widgets/setting_group.h"
#include "motchi/ui/widgets/slider.h"
#include "motchi/ui/widgets/text_field.h"

namespace motchi::ui {

namespace {
bool countSetting(const app::Setting& setting, size_t depth, size_t& remaining, bool& conditional) {
    const size_t cost = setting.kind() == app::SettingKind::Presets ? 4 : 1; // Preset bar and three icon buttons.
    if (remaining < cost) return false;
    remaining -= cost;
    conditional |= setting.conditional();
    if (setting.kind() == app::SettingKind::Group) {
        if (depth == WidgetBuildBudget::kMaxGroupDepth) return false;
        for (const auto& child : static_cast<const app::GroupSetting&>(setting).children())
            if (!countSetting(*child, depth + 1, remaining, conditional)) return false;
    }
    return true;
}
}  // namespace

bool WidgetBuildBudget::reserveWidget() {
    if (remaining == 0) {
        limited = true;
        return false;
    }
    --remaining;
    return true;
}

bool WidgetBuildBudget::reserveSetting(const app::Setting& setting, bool& conditional) {
    size_t available = remaining;
    bool hasConditional = false;
    if (!countSetting(setting, 0, available, hasConditional)) {
        limited = true;
        return false;
    }
    remaining = available;
    conditional |= hasConditional;
    return true;
}

std::unique_ptr<SettingWidget> createSettingWidget(WidgetEnv& env, app::Setting& s) {
    using K = app::SettingKind;
    switch (s.kind()) {
        case K::Bool: return std::make_unique<CheckboxWidget>(env, static_cast<app::BoolSetting&>(s));
        case K::Number: return std::make_unique<SliderWidget>(env, static_cast<app::NumberSetting&>(s));
        case K::Range: return std::make_unique<SliderWidget>(env, static_cast<app::RangeSetting&>(s));
        case K::Choice: return std::make_unique<DropdownWidget>(env, static_cast<app::ChoiceSetting&>(s));
        case K::MultiChoice: return std::make_unique<DropdownWidget>(env, static_cast<app::MultiChoiceSetting&>(s));
        case K::Color: return std::make_unique<ColorPickerWidget>(env, static_cast<app::ColorSetting&>(s));
        case K::Keybind: return std::make_unique<KeybindWidget>(env, static_cast<app::KeybindSetting&>(s));
        case K::Text: return std::make_unique<TextFieldWidget>(env, static_cast<app::TextSetting&>(s));
        case K::Group: return std::make_unique<SettingGroupWidget>(env, static_cast<app::GroupSetting&>(s));
        case K::Action: return std::make_unique<ActionWidget>(env, static_cast<app::ActionSetting&>(s));
        case K::Presets: return std::make_unique<PresetBarWidget>(env, static_cast<app::PresetsSetting&>(s));
    }
    return nullptr;
}

}  // namespace motchi::ui
