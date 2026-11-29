// Provenance: reference A native/src/gfx/draw_list.h (SHA-256 d3d8caf7e7fcdcb1dd92305adf706222b03f17860f44e2965d38d6a4111395fc),
// copied; include paths changed. Public API unchanged (S01 ports A's widgets onto it).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// CPU-side command builder. Widgets paint into a layer's DrawList; the list is cached and
// only rebuilt when that layer is invalidated, then copied (translated) into GPU memory.
#include <array>
#include <vector>

#include "motchi/core/color.h"
#include "motchi/core/geometry.h"
#include "motchi/gfx/gpu_types.h"

namespace motchi::gfx {

class DrawList {
public:
    DrawList() {
        items_.reserve(256);
        clipStack_.reserve(32);
    }

    void clear() {
        items_.clear();
        clipStack_.clear();
        clip_ = kNoClip;
        culled_ = 0;
    }
    [[nodiscard]] size_t size() const { return items_.size(); }
    [[nodiscard]] bool empty() const { return items_.empty(); }
    [[nodiscard]] const GpuInstance* data() const { return items_.data(); }

    void rect(const RectF& r, Color fill, float radius = 0);
    void rect(const RectF& r, Color fill, float radius, Color border, float borderWidth);
    void gradient(const RectF& r, Color from, Color to, bool vertical, float radius = 0, Color border = {},
                  float borderWidth = 0);
    void shadow(const RectF& r, Color color, float radius, float blur);
    void checker(const RectF& r, float radius, float cell, Color a, Color b);
    void hueBar(const RectF& r, float radius);
    void satVal(const RectF& r, float hue01, float radius);
    void glyph(const RectF& quad, float u0, float v0, float u1, float v1, Color color);

    // Clip rects are intersected with the current clip; nesting depth is unbounded (the stack
    // keeps its capacity across repaints, so steady-state painting does not allocate).
    void pushClip(const RectF& r);
    void popClip();
    [[nodiscard]] const RectF& clip() const { return clip_; }
    [[nodiscard]] size_t clipDepth() const { return clipStack_.size(); }
    // Primitives dropped because they were entirely outside the clip (diagnostics, tests).
    [[nodiscard]] size_t culled() const { return culled_; }
    [[nodiscard]] const GpuInstance& at(size_t i) const { return items_[i]; }

    // Copies all instances into `dst` (write-combined GPU memory: write-only, sequential),
    // translating by `offset` and multiplying opacity.
    void emitTo(GpuInstance* dst, Vec2 offset, float opacity) const;

private:
    static constexpr RectF kNoClip = RectF::ltrb(-1e7f, -1e7f, 1e7f, 1e7f);
    // False (and counted) when `extent` lies entirely outside the current clip.
    bool visible(const RectF& extent) {
        if (!clip_.empty() && extent.intersects(clip_)) return true;
        ++culled_;
        return false;
    }
    GpuInstance& push(const RectF& r, uint32_t flags);

    std::vector<GpuInstance> items_;
    std::vector<RectF> clipStack_;
    RectF clip_ = kNoClip;
    size_t culled_ = 0;
};

}  // namespace motchi::gfx
