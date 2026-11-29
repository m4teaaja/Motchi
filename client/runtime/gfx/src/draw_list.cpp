// Provenance: reference A native/src/gfx/draw_list.cpp (SHA-256 e51941caf0019e72715e48b98d9bbbe9da0451f98e32fdc2cfe27fad4e0d9212),
// copied; include path changed.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/gfx/draw_list.h"

#include <algorithm>
#include <cmath>

namespace motchi::gfx {

GpuInstance& DrawList::push(const RectF& r, uint32_t flags) {
    GpuInstance& g = items_.emplace_back();
    g.rect[0] = r.x;
    g.rect[1] = r.y;
    g.rect[2] = r.w;
    g.rect[3] = r.h;
    g.clip[0] = clip_.x;
    g.clip[1] = clip_.y;
    g.clip[2] = clip_.right();
    g.clip[3] = clip_.bottom();
    g.params[0] = g.params[1] = g.params[2] = g.params[3] = 0;
    g.color0 = g.color1 = g.border = 0;
    g.flags = flags;
    return g;
}

// Every primitive is culled on the CPU when it lies entirely outside the current clip, so
// scrolled-away rows and collapsed bodies cost no GPU work at all.

void DrawList::rect(const RectF& r, Color fill, float radius) {
    if (fill.a == 0 || r.empty() || !visible(r)) return;
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::Rect));
    g.params[0] = radius;
    g.color0 = fill.packed();
}

void DrawList::rect(const RectF& r, Color fill, float radius, Color border, float borderWidth) {
    if ((fill.a == 0 && border.a == 0) || r.empty() || !visible(r)) return;
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::Rect));
    g.params[0] = radius;
    g.params[1] = border.a ? borderWidth : 0;
    g.color0 = fill.packed();
    g.border = border.packed();
}

void DrawList::gradient(const RectF& r, Color from, Color to, bool vertical, float radius, Color border,
                        float borderWidth) {
    if (r.empty() || (from.a == 0 && to.a == 0 && border.a == 0) || !visible(r)) return;
    GpuInstance& g =
        push(r, makeFlags(PrimitiveKind::Rect, vertical ? kGradientVertical : kGradientHorizontal));
    g.params[0] = radius;
    g.params[1] = border.a ? borderWidth : 0;
    g.color0 = from.packed();
    g.color1 = to.packed();
    g.border = border.packed();
}

void DrawList::shadow(const RectF& r, Color color, float radius, float blur) {
    if (color.a == 0 || r.empty()) return;
    const float b = std::max(blur, 0.5f);
    if (!visible(r.inset(-b * 2))) return;  // the blur reaches beyond the rectangle
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::Rect));
    g.params[0] = radius;
    g.params[2] = b;
    g.color0 = color.packed();
}

void DrawList::checker(const RectF& r, float radius, float cell, Color a, Color b) {
    if (r.empty() || !visible(r)) return;
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::Checker));
    g.params[0] = radius;
    g.params[3] = cell;
    g.color0 = a.packed();
    g.color1 = b.packed();
}

void DrawList::hueBar(const RectF& r, float radius) {
    if (r.empty() || !visible(r)) return;
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::HueBar));
    g.params[0] = radius;
}

void DrawList::satVal(const RectF& r, float hue01, float radius) {
    if (r.empty() || !visible(r)) return;
    GpuInstance& g = push(r, makeFlags(PrimitiveKind::SatVal));
    g.params[0] = radius;
    g.params[3] = hue01;
}

void DrawList::glyph(const RectF& quad, float u0, float v0, float u1, float v1, Color color) {
    if (color.a == 0 || !visible(quad)) return;
    GpuInstance& g = push(quad, makeFlags(PrimitiveKind::Glyph));
    g.params[0] = u0;
    g.params[1] = v0;
    g.params[2] = u1;
    g.params[3] = v1;
    g.color0 = color.packed();
}

void DrawList::pushClip(const RectF& r) {
    clipStack_.push_back(clip_);
    clip_ = clip_.intersect(r);
}

void DrawList::popClip() {
    if (clipStack_.empty()) return;
    clip_ = clipStack_.back();
    clipStack_.pop_back();
}

void DrawList::emitTo(GpuInstance* dst, Vec2 offset, float opacity) const {
    const uint32_t op = static_cast<uint32_t>(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
    for (const GpuInstance& src : items_) {
        GpuInstance g = src;
        g.rect[0] += offset.x;
        g.rect[1] += offset.y;
        g.clip[0] += offset.x;
        g.clip[1] += offset.y;
        g.clip[2] += offset.x;
        g.clip[3] += offset.y;
        const uint32_t existing = (g.flags & kOpacityMask) >> kOpacityShift;
        g.flags = (g.flags & ~kOpacityMask) | (((existing * op + 127) / 255) << kOpacityShift);
        *dst++ = g;
    }
}

}  // namespace motchi::gfx
