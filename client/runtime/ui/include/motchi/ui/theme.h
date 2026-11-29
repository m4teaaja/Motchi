// Reference A: native/src/ui/theme.h (SHA-256 81ce248d4e0e3642d6e48f1cfd709bc827c0be1e02930f29ef4bd3bdec67ee33).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <cstdint>

#include "motchi/core/color.h"

namespace motchi::ui {

// Original Motchi design colours. Accent-related entries are re-derived whenever the accent changes.
struct Palette {
    Color panelBg = Color::rgb(0x030303);
    Color panelBorder = Color::rgb(0x111112);
    Color moduleDisabled = Color::rgb(0x040404);
    Color moduleHover = Color::rgb(0x100D17);
    Color moduleHoverBorder = Color::rgb(0x282335);
    Color textPrimary = Color::rgb(0xE5E4E9);
    Color textHeader = Color::rgb(0xEDEDED);
    Color textDisabled = Color::rgb(0x868587);
    Color textSecondary = Color::rgb(0x88878D);
    Color accent = Color::rgb(0x5B2CEB);
    Color textActive = Color::rgb(0xF2EFFF);
    Color sliderBg = Color::rgb(0x08070A);

    // Derived from the accent.
    Color accentDeep;    // gradient end for enabled modules / fills
    Color accentLight;   // hovered enabled module
    Color accentGlow;    // soft glow (with alpha)
    Color hairline;      // header underline
    Color selection;     // text selection
    Color shadow = Color::rgb(0x000000, 110);
    Color backdrop = Color::rgb(0x000000, 112);
};

constexpr Color kDefaultAccent = Color::rgb(0x5B2CEB);

// Re-tints the spec colours so that the default accent reproduces them exactly while any other
// accent rotates their hue and scales their saturation proportionally.
Palette derivePalette(Color accent);

// Layout dimensions in pixels at the current scale. Base values are DIPs at 100% GUI scale.
struct Metrics {
    float scale = 1;
    float columnWidth, columnSpacing, columnRadius, headerHeight;
    float rowHeight, rowSpacing, rowRadius, rowInset;
    float checkboxHeight, checkboxBox, sliderHeight, dropdownRowHeight, optionRowHeight;
    float searchWidth, searchHeight, notificationWidth, notificationHeight;
    float settingIndent, groupIndent, padding, topMargin, searchBottomMargin;
    float pickerHeight, pickerBar;
    float fontHeader, fontModule, fontSetting, fontSmall, fontIcon;
    float border;  // hairline width, at least one physical pixel

    static Metrics at(float scale);
};

// Colours and metrics change independently: an accent change only repaints cached layers, a
// scale change relayouts them.
class Theme {
public:
    void configure(Color accent, float scale);
    [[nodiscard]] const Palette& pal() const { return palette_; }
    [[nodiscard]] const Metrics& m() const { return metrics_; }
    [[nodiscard]] float scale() const { return metrics_.scale; }
    [[nodiscard]] uint32_t colorRevision() const { return colorRevision_; }
    [[nodiscard]] uint32_t metricsRevision() const { return metricsRevision_; }

private:
    Palette palette_ = derivePalette(kDefaultAccent);
    Metrics metrics_ = Metrics::at(1.0f);
    Color accent_ = kDefaultAccent;
    uint32_t colorRevision_ = 1;
    uint32_t metricsRevision_ = 1;
};

}  // namespace motchi::ui
