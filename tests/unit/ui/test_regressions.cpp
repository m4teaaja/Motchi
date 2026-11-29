// Reference A: native/tests/test_regressions.cpp (SHA-256 d6be1c9a9973f5d837c202de788d57a21ee43eaf543d941473eb51753d27675f).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
// Regression tests. Each test drives the real implementation and checks the
// behaviour that was broken (see docs/PHASE1_AUDIT.md for the issue list).
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "motchi/gfx/draw_list.h"
#include "motchi/gfx/gpu_types.h"
#include "gui_fixture.h"
#include "test.h"
#include "motchi/ui/widgets/color_picker.h"
#include "motchi/ui/widgets/dropdown.h"
#include "motchi/ui/widgets/slider.h"
#include "motchi/ui/widgets/text_field.h"

using namespace motchi;
using motchi::test::GuiFixture;
using ui::MouseButton;

namespace {

// Visible area of an instance: its rect (grown by a shadow's blur) intersected with its clip.
RectF visibleArea(const gfx::GpuInstance& g) {
    RectF r{g.rect[0], g.rect[1], g.rect[2], g.rect[3]};
    if (g.params[2] > 0 && (g.flags & 0xF) == 0) r = r.inset(-g.params[2] * 2);  // blurred rect (shadow)
    const RectF clip = RectF::ltrb(g.clip[0], g.clip[1], g.clip[2], g.clip[3]);
    return r.intersect(clip);
}

// True when nothing painted by `w` is visible outside `bounds`.
bool paintsInside(ui::UiContext& ctx, ui::Widget& w, const RectF& bounds) {
    gfx::DrawList dl;
    w.paint(ctx, dl);
    for (size_t i = 0; i < dl.size(); ++i) {
        const RectF v = visibleArea(dl.at(i));
        if (v.empty()) continue;
        if (v.x < bounds.x - 0.51f || v.y < bounds.y - 0.51f || v.right() > bounds.right() + 0.51f ||
            v.bottom() > bounds.bottom() + 0.51f)
            return false;
    }
    return true;
}

}  // namespace

// ------------------------------------------------------------------ colour picker / expanders

TEST_CASE("color picker: body is clipped to its animated height while closing and opening") {
    GuiFixture f;
    f.row("colors")->setExpanded(true);
    f.settle();
    auto* picker = f.widget<ui::ColorPickerWidget>("colors", "outline");
    CHECK(picker != nullptr);
    if (!picker) return;
    picker->setOpen(f.ctx, true);
    f.settle();
    const float fullH = picker->rect().h;
    CHECK(fullH > picker->headerRect().h * 3);
    CHECK(paintsInside(f.ctx, *picker, picker->rect()));

    picker->setOpen(f.ctx, false);
    bool sawPartial = false;
    for (int i = 0; i < 40 && picker->rect().h > picker->headerRect().h + 0.5f; ++i) {
        f.frame();
        const float h = picker->rect().h;
        if (h < fullH - 1 && h > picker->headerRect().h + 1) sawPartial = true;
        // Field, bars, cursors and the HEX box never show below the animated bottom...
        CHECK(paintsInside(f.ctx, *picker, picker->rect()));
        // ...and the next setting starts below it (no overlap).
        auto* next = f.widget<ui::ColorPickerWidget>("colors", "fill");
        CHECK(next && next->rect().y >= picker->rect().bottom() - 0.5f);
    }
    CHECK(sawPartial);
    picker->setOpen(f.ctx, true);
    for (int i = 0; i < 5; ++i) {
        f.frame();
        CHECK(paintsInside(f.ctx, *picker, picker->rect()));
    }
}

TEST_CASE("color picker: closing disables the body at once and releases capture and focus") {
    GuiFixture f;
    f.row("colors")->setExpanded(true);
    f.settle();
    auto* picker = f.widget<ui::ColorPickerWidget>("colors", "outline");
    if (!picker) {
        CHECK(false);
        return;
    }
    picker->setOpen(f.ctx, true);
    f.settle();
    const auto cat = app::Category::Render;
    const Vec2 sv = f.screen(cat, GuiFixture::center(picker->svRect()));

    f.press(sv);  // open: the field takes the drag
    CHECK(picker->dragging() && f.ctx.captured == picker);
    f.release(sv);
    CHECK(!picker->dragging() && f.ctx.captured == nullptr);

    f.click(f.screen(cat, GuiFixture::center(picker->hexRect())));  // HEX field focus
    CHECK(f.ctx.focused == picker);

    f.click(f.screen(cat, GuiFixture::center(picker->headerRect())));  // starts closing
    CHECK(!picker->isOpen());
    CHECK(f.ctx.focused != picker);  // HEX committed and focus released
    f.frame();                       // the body is still mostly visible...
    CHECK(picker->rect().h > picker->headerRect().h * 2);
    f.press(sv);                     // ...but inert
    CHECK(!picker->dragging() && f.ctx.captured == nullptr);
    f.release(sv);

    // A drag in progress ends when the picker disappears (its module collapses).
    picker->setOpen(f.ctx, true);
    f.settle();
    f.press(sv);
    CHECK(picker->dragging());
    f.row("colors")->setExpanded(false);
    f.frame();
    CHECK(!picker->dragging() && f.ctx.captured == nullptr);
    f.release(sv);
}

TEST_CASE("color picker: reversing mid-animation continues from the current height") {
    GuiFixture f;
    f.row("colors")->setExpanded(true);
    f.settle();
    auto* picker = f.widget<ui::ColorPickerWidget>("colors", "fill");
    if (!picker) {
        CHECK(false);
        return;
    }
    picker->setOpen(f.ctx, true);
    f.settle();
    const float fullH = picker->rect().h, headerH = picker->headerRect().h;
    picker->setOpen(f.ctx, false);
    for (int i = 0; i < 3; ++i) f.frame();
    const float h1 = picker->rect().h;
    CHECK(h1 < fullH - 1 && h1 > headerH + 1);
    picker->setOpen(f.ctx, true);  // reverse while closing
    f.frame();
    const float h2 = picker->rect().h;
    CHECK(h2 >= h1 - 0.5f && h2 < fullH);  // continues from where it was, no jump
    for (int i = 0; i < 2; ++i) f.frame();
    picker->setOpen(f.ctx, false);  // and reverse again while opening
    f.frame();
    CHECK(picker->rect().h <= h2 + 40 && picker->rect().h > headerH);
    f.settle();
    CHECK(std::fabs(picker->rect().h - headerH) < 0.5f);
}

TEST_CASE("expandable containers: dropdown, group and module bodies stay inside their bounds") {
    GuiFixture f;
    // Dropdown (Movement / Selection / Style).
    f.row("selection")->setExpanded(true);
    f.settle();
    auto* dd = f.widget<ui::DropdownWidget>("selection", "style");
    if (!dd) {
        CHECK(false);
        return;
    }
    const Vec2 ddHeader = f.screen(app::Category::Movement, Vec2{dd->rect().x + 20, dd->rect().y + 8});
    f.click(ddHeader);
    f.settle();
    CHECK(dd->isOpen());
    f.click(ddHeader);  // close
    for (int i = 0; i < 4; ++i) {
        f.frame();
        CHECK(paintsInside(f.ctx, *dd, dd->rect()));
    }
    // Group (Combat / Showcase / Group).
    f.row("showcase")->setExpanded(true);
    f.settle();
    auto* group = f.widget<ui::SettingGroupWidget>("showcase", "group");
    if (!group) {
        CHECK(false);
        return;
    }
    group->setOpen(true);
    f.settle();
    group->setOpen(false);
    for (int i = 0; i < 4; ++i) {
        f.frame();
        CHECK(paintsInside(f.ctx, *group, group->rect()));
    }
    // Module settings area.
    clickgui::ModuleRow* row = f.row("showcase");
    row->setExpanded(false);
    for (int i = 0; i < 4; ++i) {
        f.frame();
        CHECK(paintsInside(f.ctx, *row, row->rect()));
    }
}

TEST_CASE("rapid expand/collapse keeps rows ordered and bodies clipped") {
    GuiFixture f;
    clickgui::ModuleRow* row = f.row("showcase");
    clickgui::CategoryPanel& panel = f.panel(app::Category::Combat);
    for (int i = 0; i < 80; ++i) {
        row->setExpanded(i % 2 == 0);
        f.frame(i % 3 ? 1.0 / 60.0 : 1.0 / 240.0);
        const clickgui::ModuleRow* prev = nullptr;
        for (const auto& r : panel.rows()) {
            if (!r->occupiesSpace()) continue;
            if (prev) CHECK(r->rect().y >= prev->rect().bottom() - 0.5f);
            prev = r.get();
        }
        CHECK(paintsInside(f.ctx, *row, row->rect()));
    }
    row->setExpanded(true);
    f.settle(120);
    CHECK(row->expanded());
    CHECK(f.animator.active() == 0);  // nothing keeps animating (and requesting frames) afterwards
}

// ------------------------------------------------------------------ sliders

TEST_CASE("GUI scale slider: a drag stays smooth while the GUI rescales and commits on release") {
    GuiFixture f;
    f.row(app::client_ids::kClickGui)->setExpanded(true);
    f.settle();
    auto* slider = f.widget<ui::SliderWidget>(app::client_ids::kClickGui, app::client_ids::kScale);
    auto* setting = static_cast<app::NumberSetting*>(f.registry.findSetting(app::client_ids::kClickGui, app::client_ids::kScale));
    if (!slider || !setting) {
        CHECK(false);
        return;
    }
    const auto cat = app::Category::Client;
    const RectF track = slider->trackRect(f.theme.m());
    const Vec2 a = f.screen(cat, Vec2{track.x + track.w * 0.25f, track.y + track.h * 0.5f});
    const float span = track.w * 0.5f;

    f.press(a);  // click-to-set: preview at 25 %
    CHECK(slider->dragging() && slider->previewing());
    CHECK(setting->value() == 1.0);  // nothing applied while the button is down
    double last = slider->previewValue();
    CHECK(std::fabs(last - (0.5 + 0.25 * 1.5)) <= 0.05 + 1e-9);
    float x = a.x;
    for (int step = 1; step <= 40; ++step) {
        x = a.x + span * static_cast<float>(step) / 40.0f;
        f.move(Vec2{x, a.y});
        f.frame();
        const double v = slider->previewValue();
        CHECK(v >= last - 1e-9);         // moves in the drag direction only
        CHECK(v - last <= 0.1 + 1e-9);   // no jumps
        CHECK(v > setting->min() && v < setting->max());  // never snaps to an end
        last = v;
        if (step == 20) {
            // The layout changes under the cursor (window resized, other scale): columns move.
            f.viewport = {1280, 800};
            f.theme.configure(ui::kDefaultAccent, 1.2f);
            f.gui->setViewport(f.viewport.x, f.viewport.y);
        }
    }
    CHECK(setting->value() == 1.0);
    f.release(Vec2{x, a.y});
    CHECK(!slider->dragging() && f.ctx.captured == nullptr);
    CHECK(std::fabs(setting->value() - last) < 1e-9);  // exactly the previewed value is applied
    CHECK(std::fabs(f.theme.scale() - static_cast<float>(last)) < 1e-4f);
}

TEST_CASE("slider: a drag maps through screen space when the slider moves underneath the cursor") {
    GuiFixture f;
    f.row("showcase")->setExpanded(true);
    f.row("sliders")->setExpanded(true);
    f.settle();
    auto* slider = f.widget<ui::SliderWidget>("sliders", "count");
    auto* setting = static_cast<app::NumberSetting*>(f.registry.findSetting("sliders", "count"));
    if (!slider || !setting) {
        CHECK(false);
        return;
    }
    const auto cat = app::Category::Combat;
    const RectF track = slider->trackRect(f.theme.m());
    const Vec2 start = f.screen(cat, Vec2{track.x + track.w * 0.5f, track.y + 2});
    f.press(start);
    const float x1 = start.x + track.w * 0.1f;
    f.move(Vec2{x1, start.y});
    const double v1 = setting->value();
    CHECK(std::fabs(v1 - 38.0) <= 1.0);  // 60 % of 0..64

    f.row("showcase")->setExpanded(false);  // the slider slides up by the height of Showcase
    f.settle();
    f.move(Vec2{x1, start.y});
    CHECK(setting->value() == v1);

    f.viewport = {1500, 900};  // the columns are re-centred: the slider moves sideways
    f.gui->setViewport(f.viewport.x, f.viewport.y);
    f.settle();
    f.move(Vec2{x1, start.y});
    CHECK(setting->value() == v1);
    f.release(Vec2{x1, start.y});
    CHECK(!slider->dragging() && f.ctx.captured == nullptr);
}

TEST_CASE("input: a capture belongs to the button that started it") {
    GuiFixture f;
    f.row("sliders")->setExpanded(true);
    f.settle();
    auto* slider = f.widget<ui::SliderWidget>("sliders", "count");
    if (!slider) {
        CHECK(false);
        return;
    }
    const RectF track = slider->trackRect(f.theme.m());
    const Vec2 p = f.screen(app::Category::Combat, Vec2{track.x + track.w * 0.3f, track.y + 2});
    f.press(p);
    CHECK(slider->dragging());
    f.press(Vec2{10, 10}, MouseButton::Right);  // ignored while the left button owns the pointer
    f.release(Vec2{10, 10}, MouseButton::Right);
    CHECK(slider->dragging() && f.ctx.captured == slider);
    f.release(p);
    CHECK(!slider->dragging() && f.ctx.captured == nullptr);

    // Column drag: also owned by the left button.
    const Vec2 header = f.screen(app::Category::World, Vec2{40, 10});
    f.press(header);
    CHECK(f.gui->interactionActive());
    f.move(header + Vec2{30, 20});
    f.release(header, MouseButton::Right);
    CHECK(f.gui->interactionActive());
    f.release(header + Vec2{30, 20});
    CHECK(!f.gui->interactionActive());
    CHECK(f.state.columns[static_cast<size_t>(app::Category::World)].custom);
}

TEST_CASE("input: focus loss and closing cancel drags without committing them") {
    GuiFixture f;
    f.row(app::client_ids::kClickGui)->setExpanded(true);
    f.row("sliders")->setExpanded(true);
    f.settle();
    // Commit-on-release slider: the preview is discarded.
    auto* scale = f.widget<ui::SliderWidget>(app::client_ids::kClickGui, app::client_ids::kScale);
    auto* scaleSetting = static_cast<app::NumberSetting*>(f.registry.findSetting(app::client_ids::kClickGui, app::client_ids::kScale));
    if (!scale || !scaleSetting) {
        CHECK(false);
        return;
    }
    RectF t = scale->trackRect(f.theme.m());
    Vec2 p = f.screen(app::Category::Client, Vec2{t.x + t.w * 0.9f, t.y + 2});
    f.press(p);
    CHECK(scale->previewing());
    f.gui->cancelInteractions();  // what OverlayHost does when Minecraft loses focus or minimises
    CHECK(!scale->dragging() && !scale->previewing() && f.ctx.captured == nullptr);
    CHECK(scaleSetting->value() == 1.0);
    f.move(p + Vec2{-50, 0});
    f.release(p);
    CHECK(scaleSetting->value() == 1.0);

    // Live slider: what was applied stays, the drag ends.
    auto* count = f.widget<ui::SliderWidget>("sliders", "count");
    auto* countSetting = static_cast<app::NumberSetting*>(f.registry.findSetting("sliders", "count"));
    t = count->trackRect(f.theme.m());
    p = f.screen(app::Category::Combat, Vec2{t.x + t.w * 0.75f, t.y + 2});
    f.press(p);
    const double applied = countSetting->value();
    f.gui->cancelInteractions();
    f.move(p + Vec2{-100, 0});
    CHECK(countSetting->value() == applied && !count->dragging());
    f.release(p);

    // Text editing ends (and commits) when the GUI closes.
    f.row("showcase")->setExpanded(true);
    f.settle();
    auto* text = f.widget<ui::TextFieldWidget>("showcase", "label");
    if (!text) {
        CHECK(false);
        return;
    }
    f.click(f.screen(app::Category::Combat, Vec2{text->rect().right() - 20, text->rect().y + 8}));
    CHECK(f.ctx.focused == text);
    f.gui->character('!');
    f.gui->close();
    CHECK(f.ctx.focused == nullptr);
    CHECK(static_cast<app::TextSetting*>(f.registry.findSetting("showcase", "label"))->value() == "Motchi!");
}

TEST_CASE("input: hidden, filtered or collapsed widgets lose focus, capture and hover") {
    GuiFixture f;
    auto* mode = static_cast<app::ChoiceSetting*>(f.registry.findSetting("conditional", "mode"));
    mode->set(1);  // Custom: reveals the custom label
    f.row("conditional")->setExpanded(true);
    f.settle();
    auto* label = f.widget<ui::TextFieldWidget>("conditional", "customLabel");
    if (!label) {
        CHECK(false);
        return;
    }
    const Vec2 labelPoint = f.screen(app::Category::Movement, Vec2{label->rect().right() - 20, label->rect().y + 8});
    f.click(labelPoint);
    CHECK(f.ctx.focused == label);
    mode->set(0);  // the condition hides the focused field
    f.frame();
    CHECK(f.ctx.focused == nullptr);
    f.gui->character('x');  // typing goes to the search, not into the hidden field
    CHECK(static_cast<app::TextSetting*>(f.registry.findSetting("conditional", "customLabel"))->value().empty());

    // Search filtering hides the module.
    CHECK(f.gui->search().query() == "x");
    f.ctx.setFocus(nullptr);
    f.gui->search().clear();  // the typed "x" filtered the columns: show everything again
    mode->set(1);
    f.settle();
    f.click(labelPoint);
    CHECK(f.ctx.focused == label);
    f.gui->search().onChanged("Sliders");
    f.frame();
    CHECK(f.ctx.focused == nullptr);
    f.gui->search().onChanged("");
    f.settle();

    // The column collapses.
    f.click(labelPoint);
    CHECK(f.ctx.focused == label);
    f.click(f.screen(app::Category::Movement, Vec2{40, 10}), MouseButton::Right);
    CHECK(f.panel(app::Category::Movement).collapsed());
    CHECK(f.ctx.focused == nullptr);
    f.click(f.screen(app::Category::Movement, Vec2{40, 10}), MouseButton::Right);
    f.settle();

    // A preset/config load changes the controlling setting in a batch.
    f.click(labelPoint);
    CHECK(f.ctx.focused == label);
    f.registry.beginBatch();
    mode->set(0);
    f.registry.endBatch();
    f.frame();
    CHECK(f.ctx.focused == nullptr);
}

TEST_CASE("GUI: repeated opening and closing leaves no stuck state") {
    GuiFixture f;
    f.row("sliders")->setExpanded(true);
    f.settle();
    auto* count = f.widget<ui::SliderWidget>("sliders", "count");
    if (!count) {
        CHECK(false);
        return;
    }
    const RectF t = count->trackRect(f.theme.m());
    const Vec2 p = f.screen(app::Category::Combat, Vec2{t.x + t.w * 0.5f, t.y + 2});
    for (int i = 0; i < 200; ++i) {
        if (i % 2 == 0) f.gui->open();
        else f.gui->close();
        if (i % 7 == 0 && f.gui->isOpen()) f.press(p);  // a drag that is never released
        f.frame(i % 5 ? 1.0 / 144.0 : 1.0 / 15.0);
    }
    f.gui->close();
    f.settle(120);
    CHECK(!f.gui->visible());
    CHECK(!f.gui->interactionActive());
    CHECK(f.ctx.captured == nullptr && f.ctx.focused == nullptr && f.ctx.hovered == nullptr);
    CHECK(f.animator.active() == 0);
    f.gui->open();
    f.settle();
    f.release(p);  // the stale release of the abandoned drag changes nothing
    CHECK(!count->dragging());
}

// ------------------------------------------------------------------ invalidation

TEST_CASE("invalidation: a setting change rebuilds only the column that shows it") {
    GuiFixture f;
    f.settle();
    auto counts = [&] {
        std::vector<std::pair<uint32_t, uint32_t>> c;
        for (const auto& p : f.gui->panels()) c.emplace_back(p->layoutCount(), p->paintCount());
        return c;
    };
    const size_t combat = static_cast<size_t>(app::Category::Combat);
    const size_t movement = static_cast<size_t>(app::Category::Movement);

    auto before = counts();
    static_cast<app::BoolSetting*>(f.registry.findSetting("showcase", "toggle"))->set(false);
    f.frame();
    auto after = counts();
    for (size_t i = 0; i < after.size(); ++i) {
        CHECK(after[i].first == before[i].first);  // no relayout anywhere
        if (i == combat) CHECK(after[i].second > before[i].second);
        else CHECK(after[i].second == before[i].second);
    }

    f.settle();
    before = counts();
    static_cast<app::BoolSetting*>(f.registry.findSetting("conditional", "advanced"))->set(true);  // drives visibility
    f.frame();
    after = counts();
    for (size_t i = 0; i < after.size(); ++i) {
        if (i == movement) CHECK(after[i].first > before[i].first);
        else CHECK(after[i] == before[i]);
    }

    f.settle();
    before = counts();
    f.theme.configure(Color::rgb(0x2CEB5B), f.theme.scale());  // accent: colours only
    f.frame();
    after = counts();
    for (size_t i = 0; i < after.size(); ++i) {
        CHECK(after[i].first == before[i].first);
        CHECK(after[i].second == before[i].second + 1);
    }

    f.settle();
    before = counts();
    f.theme.configure(Color::rgb(0x2CEB5B), 1.25f);  // scale: metrics really change
    f.gui->setViewport(f.viewport.x, f.viewport.y);
    f.frame();
    after = counts();
    for (size_t i = 0; i < after.size(); ++i) CHECK(after[i].first > before[i].first);
}

TEST_CASE("glyph atlas reset: cached layers are stale until repainted") {
    GuiFixture f;
    clickgui::CategoryPanel& layer = f.panel(app::Category::Combat);
    CHECK(!layer.stale(f.ctx));
    const uint32_t gen = f.text.generation();
    gfx::DrawList scratch;
    const char* glyphs = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int px = 8; px < 200 && f.text.generation() == gen; ++px)
        f.text.draw(scratch, gfx::Font::Regular, static_cast<float>(px), 0, 100, glyphs, Color::rgb(0xFFFFFF));
    CHECK(f.text.generation() != gen);  // the atlas filled up and was reset
    CHECK(layer.stale(f.ctx));          // its glyph coordinates are no longer valid
    f.frame();
    CHECK(!layer.stale(f.ctx));
}

TEST_CASE("draw list: deep clip nesting restores every level and culls hidden primitives") {
    gfx::DrawList dl;
    std::vector<RectF> clips;
    for (int d = 0; d < 20; ++d) {
        const float i = static_cast<float>(d);
        dl.pushClip(RectF{i, i, 200 - 2 * i, 200 - 2 * i});
        clips.push_back(dl.clip());
    }
    CHECK(dl.clipDepth() == 20);
    for (int d = 19; d >= 0; --d) {
        CHECK(dl.clip() == clips[static_cast<size_t>(d)]);  // the 9th level and deeper used to lose their clip
        dl.popClip();
    }
    CHECK(dl.clipDepth() == 0 && dl.clip().w > 1e6f);
    dl.pushClip(RectF{0, 0, 10, 10});
    dl.rect(RectF{50, 50, 5, 5}, Color::rgb(0xFF0000));
    dl.shadow(RectF{40, 40, 5, 5}, Color::rgb(0, 100), 1, 2);
    CHECK(dl.size() == 0 && dl.culled() == 2);
    dl.rect(RectF{5, 5, 10, 10}, Color::rgb(0xFF0000));
    CHECK(dl.size() == 1);
    dl.popClip();
}

// ------------------------------------------------------------------ timing and scheduling

TEST_CASE("animation: the same duration at 15, 30, 60, 144 and 240 FPS") {
    const double fpsList[] = {15, 30, 60, 144, 240};
    double reference = 0;
    for (double fps : fpsList) {
        ui::Animator animator;
        ui::Invalidation inv;
        ui::Anim a;
        a.bind(animator, inv, false, 16.0f);
        a.setTarget(1.0f);
        double t = 0;
        float atThird = -1;
        const int framesThird = static_cast<int>(std::lround(fps / 3.0));
        for (int frame = 1; animator.active() && frame < 10000; ++frame) {
            animator.tick(static_cast<float>(1.0 / fps));
            t += 1.0 / fps;
            if (frame == framesThird) atThird = a.value();
        }
        // Exact exponential decay: identical progress after 1/3 s at every frame rate.
        CHECK(std::fabs(atThird - (1.0 - std::exp(-16.0 / 3.0))) < 1e-3);
        if (fps == 240) reference = t;
        if (reference > 0) CHECK(std::fabs(t - reference) <= 1.0 / 15.0 + 1e-6);
        // Finished animations stop requesting frames.
        inv.paint = inv.layout = false;
        animator.tick(1.0f / 60.0f);
        CHECK(animator.active() == 0 && !inv.paint);
    }
    // Completion time at 15 FPS vs 240 FPS (the old 1/30 s clamp doubled it at 15 FPS).
    ui::Animator slow, fast;
    ui::Invalidation i1, i2;
    ui::Anim s, q;
    s.bind(slow, i1, false, 16.0f);
    q.bind(fast, i2, false, 16.0f);
    s.setTarget(1.0f);
    q.setTarget(1.0f);
    double ts = 0, tq = 0;
    while (slow.active()) {
        slow.tick(1.0f / 15.0f);
        ts += 1.0 / 15.0;
    }
    while (fast.active()) {
        fast.tick(1.0f / 240.0f);
        tq += 1.0 / 240.0;
    }
    CHECK(std::fabs(ts - tq) <= 1.0 / 15.0 + 1e-6);
}

TEST_CASE("animation: an animation started after a long idle period does not jump") {
    ui::Animator animator;
    double clock = 0;
    animator.setClock(&clock);
    ui::Invalidation inv;
    ui::Anim a;
    a.bind(animator, inv, false, 16.0f);
    animator.advanceTo(0.0);
    clock = 500.0;    // ten minutes without frames
    a.setTarget(1.0f);  // started by an event at t = 500
    animator.advanceTo(500.016);
    CHECK(a.value() > 0.1f && a.value() < 0.35f);  // one 16 ms step, not "500 s elapsed"
}

