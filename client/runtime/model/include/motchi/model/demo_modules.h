// Provenance: reference A native/src/app/demo_modules.h (SHA-256 65d4d5a6fffd42d8ad284f62b3b76dbec24173b178ef2e08cac5aeeebf4077f3),
// adapted: include paths; the development 'perfMonitor' setting is removed (package instrumentation); the FPS Display
// module is registered; module IDs are validated. Other IDs, names and defaults are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <functional>

#include "motchi/model/module_registry.h"

namespace motchi::app {

// IDs of the Client-category settings the overlay host reads.
namespace client_ids {
inline constexpr const char* kClickGui = "clickgui";
// The Click GUI's open key is fixed (not a setting): Right Shift, SDL scancode 229. Keeping it fixed
// means the GUI can never become unreachable through configuration.
inline constexpr int kClickGuiOpenKey = 229;
inline constexpr const char* kAccent = "accent";
inline constexpr const char* kScale = "scale";
inline constexpr const char* kBackdrop = "backdrop";
inline constexpr const char* kAnimSpeed = "animationSpeed";
inline constexpr const char* kFpsLimit = "fpsLimit";
inline constexpr const char* kTooltips = "tooltips";
inline constexpr const char* kNotifications = "notifications";
inline constexpr const char* kNotifyEnabled = "enabled";
inline constexpr const char* kNotifyToggles = "moduleToggles";
inline constexpr const char* kNotifyDuration = "duration";
}  // namespace client_ids

struct ClientActions {
    std::function<void()> resetLayout;
    std::function<void()> sendTestNotification;
};

// Registers the Phase 1 module set: inert demo modules exercising every UI component, the FPS Display module, plus the
// Client modules that configure the GUI itself. No gameplay functionality.
void registerModules(ModuleRegistry& registry, const ClientActions& actions);

}  // namespace motchi::app
