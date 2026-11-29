// Reference A: native/tests/test_ui.cpp (SHA-256 ea6e44947d589241ea1fb4bc77db3b4c9f3895a601d3191452921fe97e60c4fb).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include <memory>

#include "test.h"
#include "motchi/ui/animation.h"
#include "motchi/ui/theme.h"
#include "motchi/ui/widgets/text_field.h"

using namespace motchi;

TEST_CASE("theme: default accent reproduces the design palette exactly") {
    const ui::Palette p = ui::derivePalette(ui::kDefaultAccent);
    CHECK(p.moduleHover == Color::rgb(0x100D17));
    CHECK(p.moduleHoverBorder == Color::rgb(0x282335));
    CHECK(p.textActive == Color::rgb(0xF2EFFF));
    CHECK(p.sliderBg == Color::rgb(0x08070A));
    CHECK(p.panelBg == Color::rgb(0x030303));
    CHECK(p.panelBorder == Color::rgb(0x111112));
    CHECK(p.accent == Color::rgb(0x5B2CEB));
}

TEST_CASE("theme: other accents re-tint derived colours") {
    const ui::Palette p = ui::derivePalette(Color::rgb(0x2CEB5B));  // green
    const Hsv h = toHsv(p.moduleHover);
    CHECK(h.h > 100 && h.h < 160);  // hue follows the accent
    CHECK(p.panelBg == Color::rgb(0x030303));  // neutrals stay neutral
    const ui::Palette grey = ui::derivePalette(Color::rgb(0x808080));
    CHECK(toHsv(grey.moduleHover).s < 0.01f);
}

TEST_CASE("theme: metrics scale the original dimensions") {
    const ui::Metrics m = ui::Metrics::at(2.0f);
    CHECK(m.columnWidth == 334);
    CHECK(m.headerHeight == 48);
    CHECK(m.rowHeight == 36);
    CHECK(m.searchWidth == 350);
    CHECK(m.notificationHeight == 76);
}

TEST_CASE("animation: finished animations stop updating") {
    ui::Animator animator;
    ui::Invalidation inv;
    ui::Anim a;
    a.bind(animator, inv, false, 20.0f);
    a.setTarget(1.0f);
    CHECK(animator.active() == 1);
    for (int i = 0; i < 200 && animator.active(); ++i) animator.tick(1.0f / 60.0f);
    CHECK(animator.active() == 0);
    CHECK(a.value() == 1.0f);
    {
        ui::Anim temp;
        temp.bind(animator, inv, false);
        temp.setTarget(1.0f);
        CHECK(animator.active() == 1);
    }  // destroyed while running: must unlink itself
    CHECK(animator.active() == 0);
    animator.setSpeed(0.0f);
    a.setTarget(0.0f);
    CHECK(animator.active() == 0 && a.value() == 0.0f);  // speed 0 = instant
}

TEST_CASE("text edit: insertion, selection, word navigation, limits") {
    ui::TextEdit e(10);
    e.insert("hello");
    CHECK(e.text() == "hello");
    bool changed = false;
    e.handleKey({ui::keys::Left, ui::mods::Ctrl}, changed);
    CHECK(e.caret() == 0);
    e.handleKey({ui::keys::End, ui::mods::Shift}, changed);
    CHECK(e.hasSelection());
    e.insert("hi there!");
    CHECK(e.text() == "hi there!");
    e.insert("12345");  // capped at 10 code points
    CHECK(e.text() == "hi there!1");
    e.handleKey({ui::keys::Backspace, ui::mods::Ctrl}, changed);
    CHECK(changed && e.text() == "hi there!");
    e.handleKey({ui::keys::Backspace, ui::mods::Ctrl}, changed);
    CHECK(changed && e.text() == "hi ");
    e.setCaret(0, false);
    e.handleKey({ui::keys::Backspace, 0}, changed);
    CHECK(!changed);
    e.insert("\xC3\xA9");
    e.handleKey({ui::keys::Delete, 0}, changed);
    CHECK(e.text() == "\xC3\xA9i ");
    ui::TextEdit hex(9);
    hex.accept = [](uint32_t cp) { return cp == '#' || (cp >= '0' && cp <= '9'); };
    hex.insert("#12zz34");
    CHECK(hex.text() == "#1234");
}

