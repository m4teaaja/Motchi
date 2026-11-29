// Provenance: reference A native/src/core/color.cpp (SHA-256 8f9ad948f2e006c88469d957230628e384ae5331615bc92991e5cd2afbe96ff0), copied with the include path changed.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/core/color.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace motchi {
namespace {
uint8_t toByte(float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L)); }
}  // namespace

Color Color::withAlpha(float alpha) const { return {r, g, b, toByte(alpha)}; }

Color Color::scaleAlpha(float k) const { return {r, g, b, toByte((a / 255.0f) * k)}; }

Color mix(Color a, Color b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto m = [t](uint8_t x, uint8_t y) {
        return static_cast<uint8_t>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - x) * t));
    };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), m(a.a, b.a)};
}

Hsv toHsv(Color c) {
    const float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    const float d = mx - mn;
    Hsv out;
    out.v = mx;
    out.s = mx > 0 ? d / mx : 0;
    if (d > 0) {
        if (mx == r)
            out.h = 60.0f * std::fmod((g - b) / d, 6.0f);
        else if (mx == g)
            out.h = 60.0f * ((b - r) / d + 2.0f);
        else
            out.h = 60.0f * ((r - g) / d + 4.0f);
        if (out.h < 0) out.h += 360.0f;
    }
    return out;
}

Color fromHsv(Hsv hsv, uint8_t alpha) {
    float h = std::fmod(hsv.h, 360.0f);
    if (h < 0) h += 360.0f;
    const float s = std::clamp(hsv.s, 0.0f, 1.0f), v = std::clamp(hsv.v, 0.0f, 1.0f);
    const float c = v * s;
    const float x = c * (1 - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1));
    const float m = v - c;
    float r = 0, g = 0, b = 0;
    if (h < 60) {
        r = c; g = x;
    } else if (h < 120) {
        r = x; g = c;
    } else if (h < 180) {
        g = c; b = x;
    } else if (h < 240) {
        g = x; b = c;
    } else if (h < 300) {
        r = x; b = c;
    } else {
        r = c; b = x;
    }
    return {toByte(r + m), toByte(g + m), toByte(b + m), alpha};
}

Color adjustValue(Color c, float factor) {
    Hsv h = toHsv(c);
    h.v = std::clamp(h.v * factor, 0.0f, 1.0f);
    return fromHsv(h, c.a);
}

std::optional<Color> parseHex(std::string_view text) {
    if (!text.empty() && text.front() == '#') text.remove_prefix(1);
    if (text.size() != 6 && text.size() != 8) return std::nullopt;
    uint32_t v = 0;
    for (const char ch : text) {
        int d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else return std::nullopt;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    if (text.size() == 6) return Color::rgb(v);
    return Color::rgba(v);
}

std::string toHex(Color c, bool withAlpha) {
    char buf[12];
    if (withAlpha)
        std::snprintf(buf, sizeof buf, "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
    else
        std::snprintf(buf, sizeof buf, "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

}  // namespace motchi
