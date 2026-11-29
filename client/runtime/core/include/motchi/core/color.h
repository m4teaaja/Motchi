// Provenance: reference A native/src/core/color.h (SHA-256 f71ecc1b5a7a35e98c0fd730bb098328eec86592d48598cb7779eebee7763051), copied unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace motchi {

struct Hsv {
    float h = 0;  // degrees [0, 360)
    float s = 0;  // [0, 1]
    float v = 0;  // [0, 1]
};

// Straight (non-premultiplied) 8-bit RGBA. Packs as R | G<<8 | B<<16 | A<<24 for the GPU.
struct Color {
    uint8_t r = 0, g = 0, b = 0, a = 255;

    static constexpr Color rgb(uint32_t hex, uint8_t alpha = 255) {
        return {static_cast<uint8_t>(hex >> 16), static_cast<uint8_t>(hex >> 8), static_cast<uint8_t>(hex), alpha};
    }
    static constexpr Color transparent() { return {0, 0, 0, 0}; }
    static constexpr Color rgba(uint32_t hex) {
        return {static_cast<uint8_t>(hex >> 24), static_cast<uint8_t>(hex >> 16), static_cast<uint8_t>(hex >> 8),
                static_cast<uint8_t>(hex)};
    }
    [[nodiscard]] constexpr uint32_t packed() const {
        return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
    }
    [[nodiscard]] constexpr uint32_t toRgbaHex() const {
        return (uint32_t(r) << 24) | (uint32_t(g) << 16) | (uint32_t(b) << 8) | uint32_t(a);
    }
    [[nodiscard]] Color withAlpha(float alpha) const;
    [[nodiscard]] Color scaleAlpha(float k) const;
    constexpr bool operator==(const Color&) const = default;
};

Color mix(Color a, Color b, float t);
Hsv toHsv(Color c);
Color fromHsv(Hsv hsv, uint8_t alpha = 255);
// Brightness adjustment in HSV value space, keeping hue and saturation.
Color adjustValue(Color c, float factor);

// "#RRGGBB" or "#RRGGBBAA" (leading '#' optional).
std::optional<Color> parseHex(std::string_view text);
std::string toHex(Color c, bool withAlpha);

}  // namespace motchi
