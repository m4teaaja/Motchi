// Provenance: reference A native/src/core/geometry.h (SHA-256 9252bca59eb71496934377162e7b4e6ec14d7a82e18a236d95457df3ffb13882), copied unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <algorithm>
#include <cmath>

namespace motchi {

struct Vec2 {
    float x = 0, y = 0;
    constexpr Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
    constexpr bool operator==(const Vec2&) const = default;
};

struct RectF {
    float x = 0, y = 0, w = 0, h = 0;

    static constexpr RectF ltrb(float l, float t, float r, float b) { return {l, t, r - l, b - t}; }
    [[nodiscard]] constexpr float right() const { return x + w; }
    [[nodiscard]] constexpr float bottom() const { return y + h; }
    [[nodiscard]] constexpr bool empty() const { return w <= 0 || h <= 0; }
    [[nodiscard]] constexpr bool contains(Vec2 p) const { return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h; }
    [[nodiscard]] constexpr bool intersects(const RectF& o) const {
        return x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom();
    }
    [[nodiscard]] constexpr RectF inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    [[nodiscard]] constexpr RectF inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    [[nodiscard]] constexpr RectF translated(Vec2 d) const { return {x + d.x, y + d.y, w, h}; }
    [[nodiscard]] RectF intersect(const RectF& o) const {
        const float l = std::max(x, o.x), t = std::max(y, o.y);
        const float r = std::min(right(), o.right()), b = std::min(bottom(), o.bottom());
        return ltrb(l, t, std::max(l, r), std::max(t, b));
    }
    [[nodiscard]] RectF unite(const RectF& o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        return ltrb(std::min(x, o.x), std::min(y, o.y), std::max(right(), o.right()), std::max(bottom(), o.bottom()));
    }
    constexpr bool operator==(const RectF&) const = default;
};

inline float snap(float v) { return std::round(v); }
constexpr float lerp(float a, float b, float t) { return a + (b - a) * t; }
constexpr float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

}  // namespace motchi
