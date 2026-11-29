// FPS Display: the one functional module. Behaviour (module name, four settings, "<n> FPS" readout, HUD
// module drawn whether or not the Click GUI is open, on by default) follows reference B's observable
// behaviour and is implemented independently here; no source from B is used (OD-06). Unlike B, the value is
// never a number handed in by the renderer: it comes only from host frame samples (frame_sample.h).
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "motchi/core/color.h"
#include "motchi/model/frame_sample.h"
#include "motchi/model/module_registry.h"

namespace motchi::app {

namespace fps_ids {
inline constexpr const char* kModule = "fpsDisplay";
inline constexpr const char* kScale = "scale";
inline constexpr const char* kTextColor = "textColor";
inline constexpr const char* kBackground = "background";
inline constexpr const char* kPosition = "position";
}  // namespace fps_ids

enum class HudCorner : uint8_t { TopLeft, TopRight, BottomLeft, BottomRight };

// Everything the overlay needs to draw the readout, resolved from the settings and the sampler.
struct FpsHudModel {
    std::string text;  // "60 FPS", or "60 FPS (synthetic)" for harness samples
    float scale = 2.0f;
    Color color = Color::rgb(0x8B5CF6);
    bool background = true;
    HudCorner corner = HudCorner::TopLeft;
    bool synthetic = false;
};

// Registers the module (Render category, HUD, enabled by default). Called by registerModules().
Module& registerFpsDisplay(ModuleRegistry& registry);

// Binds the registered module to a sampler. The registry must outlive the FpsDisplay (it holds a reference to the
// module). Thread affinity: hud() reads settings and so runs on the model
// owner thread; sampler() may be fed from the host dispatch thread and read from any thread.
class FpsDisplay {
public:
    // Null when the registry has no "fpsDisplay" module.
    static std::unique_ptr<FpsDisplay> attach(ModuleRegistry& registry);

    [[nodiscard]] FpsSampler& sampler() { return sampler_; }
    [[nodiscard]] const FpsSampler& sampler() const { return sampler_; }

    // Empty (nothing drawn) when the module is off, no approved counter is available, nothing was received
    // yet or the last value is stale. `nowNs` is the same monotonic clock the samples' receipt time used.
    [[nodiscard]] std::optional<FpsHudModel> hud(uint64_t nowNs) const;

    [[nodiscard]] static std::string formatText(int fps, bool synthetic);

private:
    explicit FpsDisplay(Module& module) : module_(module) {}

    Module& module_;
    FpsSampler sampler_;
};

}  // namespace motchi::app
