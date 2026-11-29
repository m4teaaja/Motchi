// Reference A: native/src/ui/theme.cpp (SHA-256 829c950a6fad3b17e8efb07847d5ee9ef432d5a7e1ba43386554e1b0a83cef70).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace motchi::ui {

Palette derivePalette(Color accent) {
    const Hsv a = toHsv(accent);
    const Hsv d = toHsv(kDefaultAccent);
    const float satRatio = d.s > 0 ? a.s / d.s : 0.0f;
    auto tint = [&](uint32_t spec) {
        const Color c = Color::rgb(spec);
        if (accent == kDefaultAccent) return c;  // exact spec colours for the default accent
        Hsv s = toHsv(c);
        s.h += a.h - d.h;
        s.s = std::clamp(s.s * satRatio, 0.0f, 1.0f);
        return fromHsv(s);
    };

    Palette p;
    p.accent = Color{accent.r, accent.g, accent.b, 255};
    p.moduleHover = tint(0x100D17);
    p.moduleHoverBorder = tint(0x282335);
    p.textActive = tint(0xF2EFFF);
    p.sliderBg = tint(0x08070A);
    p.accentDeep = fromHsv({a.h + 6.0f, std::min(1.0f, a.s * 1.04f), a.v * 0.58f});
    p.accentLight = fromHsv({a.h - 3.0f, a.s * 0.92f, std::min(1.0f, a.v * 1.12f)});
    p.accentGlow = p.accent.withAlpha(0.28f);
    p.hairline = p.accent.withAlpha(0.85f);
    p.selection = p.accent.withAlpha(0.38f);
    return p;
}

Metrics Metrics::at(float s) {
    Metrics m;
    m.scale = s;
    m.columnWidth = 167 * s;
    m.columnSpacing = 4.5f * s;
    m.columnRadius = 3.5f * s;
    m.headerHeight = 24 * s;
    m.rowHeight = 18 * s;
    m.rowSpacing = 2.5f * s;
    m.rowRadius = 2 * s;
    m.rowInset = 3 * s;
    m.checkboxHeight = 18 * s;
    m.checkboxBox = 10 * s;
    m.sliderHeight = 31 * s;
    m.dropdownRowHeight = 22 * s;
    m.optionRowHeight = 18 * s;
    m.searchWidth = 175 * s;
    m.searchHeight = 24 * s;
    m.notificationWidth = 184 * s;
    m.notificationHeight = 38 * s;
    m.settingIndent = 4 * s;
    m.groupIndent = 6 * s;
    m.padding = 4 * s;
    m.topMargin = 18 * s;
    m.searchBottomMargin = 38 * s;
    m.pickerHeight = 72 * s;
    m.pickerBar = 8 * s;
    m.fontHeader = 12.5f * s;
    m.fontModule = 11.5f * s;
    m.fontSetting = 10.5f * s;
    m.fontSmall = 9.5f * s;
    m.fontIcon = 8 * s;
    m.border = std::max(1.0f, std::floor(s));
    return m;
}

void Theme::configure(Color accent, float scale) {
    scale = std::clamp(scale, 0.5f, 4.0f);
    if (!(accent == accent_)) {
        palette_ = derivePalette(accent);
        accent_ = accent;
        ++colorRevision_;
    }
    if (std::fabs(scale - metrics_.scale) >= 1e-4f) {
        metrics_ = Metrics::at(scale);
        ++metricsRevision_;
    }
}

}  // namespace motchi::ui
