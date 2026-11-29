// Host-published surface facts for one Runtime V1 surface generation. Independently authored (S02) from the
// Runtime V1 contract; the usable-surface rule (visible, focused, not minimized, non-empty) follows reference A
// OverlayHost::syncTarget.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstdint>

#include "motchi/core/geometry.h"
#include "motchi/runtime_v1.h"

namespace motchi::overlay {

// Immutable once published. The physical client size is the mapping authority; the framebuffer size is
// informational and may differ from it by at most MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX per axis.
struct SurfaceSnapshot {
    uint64_t generation = 0;  // 0: no surface published yet
    uint32_t flags = 0;       // MOTCHI_RT_SURFACE_*
    uint32_t clientWidth = 0, clientHeight = 0;
    uint32_t framebufferWidth = 0, framebufferHeight = 0;
    uint32_t dpiX = 96, dpiY = 96;

    // Validates `info` with the Runtime V1 reference rules (identity, strictly increasing generation,
    // extents, DPI, framebuffer tolerance) and fills `out` on MOTCHI_RT_OK only.
    static motchi_rt_status fromInfo(const motchi_rt_surface_info* info, uint64_t approvedHandle,
                                     uint64_t lastGeneration, SurfaceSnapshot& out);

    [[nodiscard]] bool focused() const { return (flags & MOTCHI_RT_SURFACE_FOCUSED) != 0; }
    [[nodiscard]] bool visible() const { return (flags & MOTCHI_RT_SURFACE_VISIBLE) != 0; }
    [[nodiscard]] bool minimized() const { return (flags & MOTCHI_RT_SURFACE_MINIMIZED) != 0; }
    // A surface the overlay may draw on (A: not minimized, foreground, non-empty client area).
    [[nodiscard]] bool usable() const {
        return generation != 0 && visible() && focused() && !minimized() && clientWidth > 0 && clientHeight > 0;
    }
    // Viewport in physical pixels (client size of this generation).
    [[nodiscard]] Vec2 viewport() const {
        return {static_cast<float>(clientWidth), static_cast<float>(clientHeight)};
    }
    // UI scale from DPI (A: dpi / 96).
    [[nodiscard]] float dpiScale() const { return static_cast<float>(dpiX) / 96.0f; }
    // Maps a Runtime V1 normalized pointer position ([0, 1] of the client area) to viewport pixels.
    [[nodiscard]] Vec2 mapNormalized(float nx, float ny) const {
        return {clamp01(nx) * static_cast<float>(clientWidth), clamp01(ny) * static_cast<float>(clientHeight)};
    }
};

}  // namespace motchi::overlay
