// Provenance: reference A native/src/gfx/gpu_types.h (SHA-256 232fa66a373489d0fa2fe40b141642a9fac59b370c5f646ae0095b547c24dbe9),
// copied; source-to-shader layout assertions added (offsets must match `struct Instance` in shaders/ui.hlsl,
// checked against the compiled shader's reflection by tests/unit/gfx).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <cstdint>

namespace motchi::gfx {

// One UI primitive. Layout must match `struct Instance` in shaders/ui.hlsl (64 bytes).
struct GpuInstance {
    float rect[4];    // x, y, w, h in viewport pixels
    float clip[4];    // left, top, right, bottom in viewport pixels
    float params[4];  // rect kinds: radius, border width, blur, extra ; glyph: u0, v0, u1, v1
    uint32_t color0;  // packed RGBA8 (straight alpha)
    uint32_t color1;  // gradient end / checker second color
    uint32_t border;
    uint32_t flags;   // kind | gradient << 4 | opacity << 8
};
static_assert(sizeof(GpuInstance) == 64);
static_assert(offsetof(GpuInstance, rect) == 0 && offsetof(GpuInstance, clip) == 16 &&
              offsetof(GpuInstance, params) == 32 && offsetof(GpuInstance, color0) == 48 &&
              offsetof(GpuInstance, color1) == 52 && offsetof(GpuInstance, border) == 56 &&
              offsetof(GpuInstance, flags) == 60);

enum class PrimitiveKind : uint32_t { Rect = 0, Glyph = 1, Checker = 2, HueBar = 3, SatVal = 4 };

constexpr uint32_t kGradientNone = 0;
constexpr uint32_t kGradientHorizontal = 1;
constexpr uint32_t kGradientVertical = 2;
constexpr uint32_t kOpacityShift = 8;
constexpr uint32_t kOpacityMask = 0xFFu << kOpacityShift;

constexpr uint32_t makeFlags(PrimitiveKind kind, uint32_t gradient = kGradientNone) {
    return static_cast<uint32_t>(kind) | (gradient << 4) | kOpacityMask;
}

}  // namespace motchi::gfx
