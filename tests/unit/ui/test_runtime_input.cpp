#include "gui_fixture.h"
#include "test.h"

#include <cmath>

#include "motchi/model/fps_display.h"
#include "motchi/ui/widgets/slider.h"
#include "motchi/ui/widgets/dropdown.h"
#include "motchi/ui/widgets/color_picker.h"
#include "motchi/ui/widgets/preset_bar.h"
#include "motchi/ui/widgets/setting_factory.h"

using namespace motchi;
using test::GuiFixture;

namespace {
uint8_t event(GuiFixture& f, uint16_t kind, uint32_t code = 0, int32_t value = 0,
              std::optional<Vec2> p = std::nullopt, uint16_t modifiers = 0) {
    motchi_rt_input_event input{};
    input.kind = kind;
    input.code = code;
    input.value = value;
    input.modifiers = modifiers;
    return f.gui->routeInput(input, p, f.now);
}
constexpr auto pass = MOTCHI_RT_DISPOSITION_PASS;
constexpr auto used = MOTCHI_RT_DISPOSITION_CONSUMED;
}  // namespace

TEST_CASE("Runtime V1: closed pass-through and search owns physical keys separately from text") {
    GuiFixture f;
    f.gui->close();
    for (uint16_t kind = MOTCHI_RT_INPUT_KEY; kind <= MOTCHI_RT_INPUT_CANCEL; ++kind)
        CHECK(event(f, kind, 1, 1) == pass);
    f.gui->open();
    f.settle();
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 1) == pass);  // A
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x21, 1, {}, MOTCHI_RT_MOD_CTRL) == used);  // Ctrl+F
    CHECK(f.gui->wantsKeys());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 0) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 1) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 0) == used);
    CHECK(f.gui->search().query().empty());
    CHECK(event(f, MOTCHI_RT_INPUT_TEXT, 0x00E9) == used);
    CHECK(f.gui->search().query() == "\xC3\xA9");
    CHECK(event(f, MOTCHI_RT_INPUT_TEXT, 0xD800) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 1) == used);
    CHECK(!f.gui->wantsKeys() && f.gui->search().query().empty());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 2) == used);
    CHECK(!f.gui->takeCloseRequest());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x21, 0) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 0) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 1) == used);
    CHECK(f.gui->takeCloseRequest());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 2) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 0) == used);
    CHECK(!f.gui->takeCloseRequest());
}

TEST_CASE("Runtime V1: keybind make, repeat, break, reset and cancellation") {
    GuiFixture f;
    f.row("inputs")->setExpanded(true);
    f.settle();
    auto* w = f.widget<ui::SettingWidget>("inputs", "secondary");
    if (!w) {
        CHECK(false);
        return;
    }
    auto* bind = static_cast<app::KeybindSetting*>(f.registry.findSetting("inputs", "secondary"));
    const Vec2 pos = f.screen(app::Category::Render, GuiFixture::center(w->rect()));
    f.click(pos);
    CHECK(f.gui->wantsKeys());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE01D, 2) == pass);
    CHECK(bind->key() == 0);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE01D, 1) == used);
    CHECK(bind->key() == ui::keys::RCtrl && !f.gui->wantsKeys());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE01D, 2) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE01D, 0) == used);
    f.click(pos);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!f.gui->wantsKeys() && bind->key() == ui::keys::RCtrl);
    f.click(pos, ui::MouseButton::Right);
    CHECK(bind->key() == 0);
}

TEST_CASE("Runtime V1: CANCEL resynchronizes selection and column drag") {
    GuiFixture f;
    const auto search = f.gui->search().bounds();
    const Vec2 p = GuiFixture::center(search);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, p) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, p) == used);
    CHECK(f.ctx.captured == f.gui->search().field() && f.gui->wantsKeys());
    CHECK(event(f, MOTCHI_RT_INPUT_TEXT, 'W') == used);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!f.ctx.captured && !f.ctx.focused && !f.ctx.hovered);
    CHECK(f.gui->search().query() == "W");
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, p) == used);
    f.gui->search().clear();
    f.settle();

    const auto category = app::Category::World;
    const auto old = f.gui->panelPosition(category);
    const Vec2 header = old + Vec2{30, 8};
    const Vec2 delta{17, 23};
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, header) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_MOVE, 0, 0, header + delta) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!f.gui->interactionActive());
    CHECK(f.gui->panelPosition(category) == old + delta);
    CHECK(f.state.columns[static_cast<size_t>(category)].custom);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, header + delta) == used);

    f.row("inputs")->setExpanded(true);
    f.settle();
    auto* title = f.widget<ui::SettingWidget>("inputs", "title");
    if (!title) {
        CHECK(false);
        return;
    }
    const auto& setting = static_cast<const app::TextSetting&>(*title->setting());
    const auto rect = title->rect();
    const Vec2 caret = f.screen(app::Category::Render, {rect.right() - 15, rect.y + rect.h / 2});
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, caret) == used);
    CHECK(f.ctx.captured == title && f.ctx.focused == title);
    CHECK(event(f, MOTCHI_RT_INPUT_TEXT, '!') == used);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!f.ctx.captured && !f.ctx.focused && setting.value() == "Hello!");
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, caret) == used);
}

TEST_CASE("Runtime V1: CANCEL discards the scale preview") {
    GuiFixture f;
    f.row(app::client_ids::kClickGui)->setExpanded(true);
    f.settle();
    auto* scale = f.widget<ui::SliderWidget>(app::client_ids::kClickGui, app::client_ids::kScale);
    if (!scale) {
        CHECK(false);
        return;
    }
    const auto& setting = static_cast<const app::NumberSetting&>(*scale->setting());
    const auto t = scale->trackRect(f.theme.m());
    const Vec2 p = f.screen(app::Category::Client, {t.x + t.w * 0.85f, t.y + 2});
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, p) == used);
    CHECK(scale->dragging() && scale->previewing() && setting.value() == 1.0);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!scale->dragging() && !scale->previewing() && setting.value() == 1.0);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, p) == used);
    CHECK(setting.value() == 1.0);
}

TEST_CASE("Clipboard: search selection uses injected UTF-8 clipboard") {
    GuiFixture f;
    event(f, MOTCHI_RT_INPUT_TEXT, 'A');
    event(f, MOTCHI_RT_INPUT_TEXT, 0x00E9);
    const auto chord = [&](uint32_t scan) {
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, scan, 1, {}, MOTCHI_RT_MOD_CTRL) == used);
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, scan, 0, {}, MOTCHI_RT_MOD_CTRL) == used);
    };
    chord(0x1E);  // select all
    chord(0x2D);  // cut
    char buffer[16];
    CHECK(f.clipboard.readText(buffer) == "A\xC3\xA9" && f.gui->search().query().empty());
    chord(0x2F);  // paste
    CHECK(f.gui->search().query() == "A\xC3\xA9");
}

TEST_CASE("Frame scheduling: idle, delayed tooltip, cancel and close") {
    GuiFixture f;
    auto count = [&] { return f.gui->buildFrame(f.now).layers.size(); };
    const size_t ordinary = count();
    CHECK(ordinary == app::kCategoryCount + 2);
    CHECK(f.nextFrameAt == 0);
    const Vec2 p = f.screen(app::Category::Combat, {12, 32});
    f.move(p);
    const double showAt = f.now + 0.55;
    f.frame(0.54);
    CHECK(count() == ordinary);
    f.frame(0.009);
    CHECK(count() == ordinary);
    f.frame(0.002);
    CHECK(f.now >= showAt && count() == ordinary + 1);
    f.gui->cancelInteractions();
    f.settle();
    CHECK(count() == ordinary && f.nextFrameAt == 0);
    f.gui->close();
    // A stops presenting below 0.002 opacity, slightly before its animation unlinks.
    f.frame(0.125);
    f.frame(0.245);
    CHECK(count() == 0 && f.nextFrameAt == 0);
    CHECK(f.animator.active() == 1);
    f.clock.step(10.0);
    f.ctx.now = f.now;
    f.gui->open();
    const auto reopened = f.gui->buildFrame(f.now);
    CHECK(!reopened.layers.empty() && reopened.layers.front()->opacity > 0.98f);
}

TEST_CASE("Wheel: one detent scrolls three row pitches at the current scale") {
    GuiFixture f;
    f.viewport.y = 320;
    f.gui->setViewport(f.viewport.x, f.viewport.y);
    f.settle();
    auto& panel = f.panel(app::Category::World);
    const float before = panel.rows().front()->rect().y;
    const Vec2 p = panel.offset + Vec2{30, 40};
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_MOVE, 0, 0, p) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_WHEEL, 0, -120) == used);
    f.settle();
    const auto& metrics = f.theme.m();
    CHECK(std::abs(before - panel.rows().front()->rect().y - (metrics.rowHeight + metrics.rowSpacing) * 3) < 0.01f);
    CHECK(panel.hitTest({30, panel.localBounds().h + 1}) == nullptr);
}

TEST_CASE("Wheel: explicit viewport position targets the first wheel after open") {
    GuiFixture f;
    f.viewport.y = 320;
    f.gui->setViewport(f.viewport.x, f.viewport.y);
    f.settle();
    auto& panel = f.panel(app::Category::World);
    const Vec2 pos = panel.offset + Vec2{30, 40};
    const float before = panel.rows().front()->rect().y;
    f.move({0, 0});
    f.gui->close();
    f.gui->open();
    CHECK(event(f, MOTCHI_RT_INPUT_WHEEL, 1, -120, pos) == used);
    f.settle();
    const float scrollPitch = (f.theme.m().rowHeight + f.theme.m().rowSpacing) * 3;
    CHECK(std::abs(before - panel.rows().front()->rect().y - scrollPitch) < 0.01f);
    CHECK(event(f, MOTCHI_RT_INPUT_WHEEL, 0, 120, pos) == used);
    f.settle();
    CHECK(panel.rows().front()->rect().y == before);
}

TEST_CASE("Selection: opening gates options and single choice closes while multi stays open") {
    GuiFixture f;
    f.row("selection")->setExpanded(true);
    f.settle();
    auto* single = f.widget<ui::DropdownWidget>("selection", "style");
    auto* multi = f.widget<ui::DropdownWidget>("selection", "targets");
    if (!single || !multi) {
        CHECK(false);
        return;
    }
    const auto place = [&](ui::Widget& widget, float y) {
        const auto r = widget.rect();
        return f.screen(app::Category::Movement, {r.x + r.w / 2, r.y + y});
    };
    const auto& m = f.theme.m();
    auto& choice = static_cast<const app::ChoiceSetting&>(*single->setting());
    auto& choices = static_cast<const app::MultiChoiceSetting&>(*multi->setting());
    f.click(place(*single, 5));
    f.frame(1.0 / 30);
    f.click(place(*single, m.dropdownRowHeight + 6));
    CHECK(choice.index() == 1 && single->isOpen());
    f.settle();
    f.click(place(*single, m.dropdownRowHeight + 6));
    CHECK(choice.index() == 0 && !single->isOpen());
    f.settle();
    f.click(place(*multi, 5));
    f.settle();
    CHECK(choices.selected(0));
    f.click(place(*multi, m.dropdownRowHeight + 6));
    CHECK(!choices.selected(0) && multi->isOpen());
}

TEST_CASE("Range slider: nearest handle moves and clamps at the other handle") {
    GuiFixture f;
    f.row("showcase")->setExpanded(true);
    f.settle();
    auto* slider = f.widget<ui::SliderWidget>("showcase", "range");
    if (!slider) {
        CHECK(false);
        return;
    }
    const auto& range = static_cast<const app::RangeSetting&>(*slider->setting());
    const auto t = slider->trackRect(f.theme.m());
    const auto point = [&](float fraction) {
        return f.screen(app::Category::Combat, {t.x + fraction * t.w, t.y + 2});
    };
    f.press(point(0.2f));
    f.move(point(0.8f));
    f.release(point(0.8f));
    CHECK(range.low() == 6 && range.high() == 6);
    f.press(point(0.7f));
    f.move(point(0.9f));
    f.release(point(0.9f));
    CHECK(range.low() == 6 && range.high() == 9);
}

TEST_CASE("Frame scheduling: frozen A transitions keep their appearance without polling") {
    GuiFixture f;
    auto* row = f.row("showcase");
    row->setExpanded(true);
    f.frame(1.0 / 60.0);
    const float height = row->rect().h;
    f.animator.setSpeed(0);
    f.frame(20.0);
    CHECK(row->rect().h == height && f.nextFrameAt == 0);
    f.animator.setSpeed(1);
    f.frame(1.0 / 60.0);
    CHECK(row->rect().h > height);
    f.settle();
    CHECK(f.animator.active() == 0 && f.nextFrameAt == 0);
}

TEST_CASE("Tooltip: A clamps an edge tooltip after its first layout") {
    GuiFixture f;
    const auto category = app::Category::Combat;
    const Vec2 header = f.gui->panelPosition(category) + Vec2{20, 8};
    f.press(header);
    f.move({f.viewport.x, header.y});
    f.release({f.viewport.x, header.y});
    f.settle();
    f.move(f.gui->panelPosition(category) + Vec2{15, 32});
    f.clock.step(0.551);
    const auto first = f.gui->buildFrame(f.now);
    if (first.layers.size() != app::kCategoryCount + 3) {
        CHECK(false);
        return;
    }
    CHECK(first.layers.back()->bounds().right() > f.viewport.x);
    // Another frame uses the measured width. The first frame's placement matches A.
    f.clock.step(1.0 / 60.0);
    const auto measured = f.gui->buildFrame(f.now);
    CHECK(measured.layers.back()->bounds().right() <= f.viewport.x - 4);
}

TEST_CASE("Nested group: descendants are inert during expansion and from the start of collapse") {
    GuiFixture f;
    auto* advanced = static_cast<app::BoolSetting*>(f.registry.findSetting("conditional", "advanced"));
    advanced->set(true);
    f.row("conditional")->setExpanded(true);
    f.settle();
    auto* inner = f.widget<ui::SettingGroupWidget>("conditional", "nested");
    auto* tint = f.widget<ui::SettingWidget>("conditional", "tint");
    if (!inner || !tint) {
        CHECK(false);
        return;
    }
    auto& panel = f.panel(app::Category::Movement);
    inner->setOpen(true);
    f.frame(1.0 / 30.0);
    auto point = GuiFixture::center(tint->rect());
    CHECK(panel.hitTest(point) != tint);
    f.settle();
    point = GuiFixture::center(tint->rect());
    CHECK(panel.hitTest(point) == tint && panel.reaches(tint));
    inner->setOpen(false);
    CHECK(panel.hitTest(point) != tint && !panel.reaches(tint));
}

TEST_CASE("S03 catalog: FPS Display is the first Render row with its own geometry and settings") {
    GuiFixture f;
    auto& render = f.panel(app::Category::Render);
    auto* fps = f.row(app::fps_ids::kModule);
    if (!fps || render.rows().empty()) {
        CHECK(false);
        return;
    }
    CHECK(render.rows().front().get() == fps && fps->module().enabled());
    const auto& m = f.theme.m();
    const RectF expected{m.rowInset, m.headerHeight + 3 * m.scale, m.columnWidth - 2 * m.rowInset, m.rowHeight};
    CHECK(fps->rect() == expected);
    CHECK(render.hitTest(GuiFixture::center(expected)) == fps);
    fps->setExpanded(true);
    f.settle();
    auto* scale = f.widget<ui::SliderWidget>(app::fps_ids::kModule, app::fps_ids::kScale);
    CHECK(scale && render.hitTest(GuiFixture::center(scale->rect())) == scale);
    CHECK(f.registry.findSetting(app::client_ids::kClickGui, "perfMonitor") == nullptr);
}

TEST_CASE("HEX edit: CANCEL and capture loss discard, blur and user close commit") {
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
    const auto& setting = static_cast<const app::ColorSetting&>(*picker->setting());
    const auto initial = setting.value();
    const Vec2 hex = f.screen(app::Category::Render, GuiFixture::center(picker->hexRect()));
    const auto typeHex = [&](std::string_view digits) {
        f.click(hex);
        CHECK(f.ctx.focused == picker);
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 1, {}, MOTCHI_RT_MOD_CTRL) == used);
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 0, {}, MOTCHI_RT_MOD_CTRL) == used);
        for (unsigned char cp : digits) CHECK(event(f, MOTCHI_RT_INPUT_TEXT, cp) == used);
    };

    typeHex("123456");
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(!f.ctx.focused && setting.value() == initial);
    typeHex("ABCDEF");
    f.gui->cancelInteractions();  // Platform capture-loss entry point.
    CHECK(!f.ctx.focused && setting.value() == initial);
    typeHex("123456");
    f.click({0, 0});
    CHECK(!f.ctx.focused && setting.value() == *parseHex("#123456"));
    typeHex("ABCDEF");
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 1) == used);  // Escape blurs the active widget.
    CHECK(!f.gui->takeCloseRequest() && setting.value() == *parseHex("#ABCDEF"));
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 0) == used);
    typeHex("987654");
    f.gui->close();  // User toggle.
    CHECK(!f.ctx.focused && setting.value() == *parseHex("#987654"));
}

TEST_CASE("Runtime V1: break follows consumed make across CANCEL and close") {
    GuiFixture f;
    const Vec2 search = GuiFixture::center(f.gui->search().bounds());
    const Vec2 empty{0, 0};
    f.ctx.setFocus(f.gui->search().field());
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 1) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, search) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_CANCEL) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 0) == used);
    // A stale left break must leave a new right press active.
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 2, 1, empty) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, search) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, search) == pass);

    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 1) == used);
    CHECK(f.gui->takeCloseRequest());
    f.gui->close();
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x01, 0) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 2, 0, empty) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 1) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 1, search) == pass);
    f.gui->open();
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x1E, 0) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 1, 0, search) == pass);
}

TEST_CASE("Runtime V1: saturated ledger keeps every admitted key and button") {
    GuiFixture f;
    for (uint32_t n = 1; n <= 127; ++n) {
        for (uint32_t scan : {n, 0xE000u | n}) {
            f.ctx.setFocus(f.gui->search().field());
            CHECK(event(f, MOTCHI_RT_INPUT_KEY, scan, 1) == used);
        }
    }
    for (uint32_t b = 1; b <= MOTCHI_RT_MAX_MOUSE_BUTTON; ++b)
        CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, b, 1, Vec2{}) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 1, 1) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0x80, 1) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE000, 1) == pass);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, MOTCHI_RT_MAX_MOUSE_BUTTON + 1, 1, Vec2{}) == pass);
    f.gui->cancelInteractions();
    f.gui->close();
    for (uint32_t n = 1; n <= 127; ++n) {
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, n, 0) == used);
        CHECK(event(f, MOTCHI_RT_INPUT_KEY, 0xE000u | n, 0) == used);
    }
    for (uint32_t b = 1; b <= MOTCHI_RT_MAX_MOUSE_BUTTON; ++b)
        CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, b, 0) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_KEY, 1, 0) == pass);
}

TEST_CASE("Runtime V1: host button ordinal 2 maps to right and 3 maps to middle") {
    GuiFixture f;
    const Vec2 header = f.gui->panelPosition(app::Category::World) + Vec2{30, 8};
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 3, 1, header) == used);
    CHECK(!f.panel(app::Category::World).collapsed());
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 3, 0, header) == used);
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 2, 1, header) == used);
    CHECK(f.panel(app::Category::World).collapsed());
    CHECK(event(f, MOTCHI_RT_INPUT_MOUSE_BUTTON, 2, 0, header) == used);
}

TEST_CASE("Clipboard: both byte limits reject whole messages and preserve contents") {
    test::MockClipboard clipboard;
    std::string limit(ui::Clipboard::kMaxBytes, 'A');
    std::vector<char> buffer(limit.size() + 1, '!');
    CHECK(clipboard.writeText(limit));
    CHECK(clipboard.readText(buffer) == limit);
    CHECK(buffer.back() == '!');
    CHECK(!clipboard.writeText(limit + "B"));
    CHECK(!clipboard.writeText("\xC3"));
    CHECK(clipboard.readText(buffer) == limit);
    CHECK(clipboard.readText(std::span(buffer).first(limit.size() - 1)).empty());

    class OversizeRead final : public ui::Clipboard {
        size_t readUtf8(std::span<char> bytes) override { return bytes.size() + 1; }
        bool writeUtf8(std::string_view) override { return false; }
    } oversizeRead;
    CHECK(oversizeRead.readText(buffer).empty());
}

TEST_CASE("Catalog: a root at depth eight fits and a depth-nine subtree is omitted") {
    GuiFixture f;
    app::ModuleRegistry registry;
    auto& module = registry.add("deep", "Deep", "", app::Category::Combat).setToggleable(false);
    auto addBranch = [&](const char* id, size_t depth) {
        auto* group = &module.add<app::GroupSetting>(id, "Group", "");
        for (size_t i = 1; i < depth; ++i) group = &group->add<app::GroupSetting>("nested", "Group", "");
        group->add<app::BoolSetting>("leaf", "Leaf", "", false);
    };
    addBranch("too_deep", ui::WidgetBuildBudget::kMaxGroupDepth + 1);
    addBranch("accepted", ui::WidgetBuildBudget::kMaxGroupDepth);
    registry.finalize();
    int notices = 0;
    f.ctx.notify = [&](std::string_view title, std::string_view) {
        CHECK(title == "ClickGUI catalog limit");
        ++notices;
    };
    f.gui.reset();
    clickgui::ClickGui limited(f.ctx, f.animator, registry, nullptr, f.state);
    const auto& row = limited.panel(app::Category::Combat)->rows().front();
    CHECK(notices == 1);
    CHECK(!GuiFixture::findIn(row->settings(), "too_deep"));
    CHECK(GuiFixture::findIn(row->settings(), "accepted"));
    CHECK(GuiFixture::findIn(row->settings(), "leaf"));
}

TEST_CASE("Catalog: shared widget quota rejects an oversized subtree and stops at 1024 widgets") {
    GuiFixture f;
    app::ModuleRegistry registry;
    auto& module = registry.add("wide", "Wide", "", app::Category::Combat).setToggleable(false);
    auto& group = module.add<app::GroupSetting>("too_wide", "Too wide", "");
    for (size_t i = 0; i < ui::WidgetBuildBudget::kMaxWidgets; ++i) {
        const std::string id = "setting" + std::to_string(i);
        group.add<app::BoolSetting>(id, "Leaf", "", false);
        module.add<app::BoolSetting>(id, "Leaf", "", false);
    }
    auto& late = registry.add("late", "Late", "", app::Category::World).setToggleable(false);
    late.add<app::BoolSetting>("leaf", "Leaf", "", false);
    registry.finalize();
    int notices = 0;
    f.ctx.notify = [&](std::string_view title, std::string_view) {
        CHECK(title == "ClickGUI catalog limit");
        ++notices;
    };
    f.gui.reset();
    clickgui::ClickGui limited(f.ctx, f.animator, registry, nullptr, f.state);
    const auto& row = limited.panel(app::Category::Combat)->rows().front();
    CHECK(notices == 1);
    CHECK(!GuiFixture::findIn(row->settings(), "too_wide"));
    CHECK(row->settings().size() == ui::WidgetBuildBudget::kMaxWidgets - 2); // Search field and module row.
    CHECK(limited.panel(app::Category::World)->rows().empty());
}

TEST_CASE("Presets: synchronous store is visibly unavailable and UI dispatch performs no I/O") {
    using config::IoStatus;
    class CountingFileSystem final : public config::FileSystem {
    public:
        int calls = 0;
    private:
        IoStatus touch() { ++calls; return {}; }
        IoStatus stat(const std::filesystem::path&, config::FileStat&) override { return touch(); }
        IoStatus readFile(const std::filesystem::path&, size_t, std::string&, bool) override { return touch(); }
        IoStatus createDirectory(const std::filesystem::path&) override { return touch(); }
        IoStatus writeNew(const std::filesystem::path&, std::string_view) override { return touch(); }
        IoStatus replace(const std::filesystem::path&, const std::filesystem::path&,
                         const std::filesystem::path*) override { return touch(); }
        IoStatus rename(const std::filesystem::path&, const std::filesystem::path&, bool) override { return touch(); }
        IoStatus remove(const std::filesystem::path&) override { return touch(); }
        IoStatus copyNew(const std::filesystem::path&, const std::filesystem::path&) override { return touch(); }
        IoStatus listFiles(const std::filesystem::path&, size_t, std::vector<std::string>&) override { return touch(); }
        IoStatus lock(const std::filesystem::path&, std::unique_ptr<config::FileLock>& result) override {
            result = std::make_unique<config::FileLock>();
            return touch();
        }
        std::string tempSuffix() override { ++calls; return "tmp1-1"; }
        void sleepMs(uint32_t) override { ++calls; }
    };

    GuiFixture f;
    auto root = config::ScopedRoot::make(std::filesystem::current_path() / "ui-preset-fixture");
    if (!root) {
        CHECK(false);
        return;
    }
    auto fs = std::make_shared<CountingFileSystem>();
    app::ConfigStore store(*root, nullptr, nullptr, fs);
    CHECK(store.writable());
    const int setupCalls = fs->calls;
    ui::Invalidation inv;
    ui::WidgetEnv env{inv, f.animator, &store, &f.registry};
    app::PresetsSetting setting("presets", "Presets", "");
    ui::PresetBarWidget widget(env, setting);
    widget.layout(f.ctx, 0, 0, 165);
    CHECK(fs->calls == setupCalls);
    int notices = 0;
    f.ctx.notify = [&](std::string_view title, std::string_view) {
        CHECK(title == "Presets unavailable");
        ++notices;
    };
    for (unsigned char cp : std::string_view("Review")) CHECK(widget.onChar(f.ctx, cp));
    widget.layout(f.ctx, 0, 0, 165);
    const float button = f.theme.m().checkboxHeight;
    const float right = 165 - f.theme.m().padding * 0.5f - button * 0.5f;
    for (int i = 0; i < 3; ++i) {
        const Vec2 p{right - static_cast<float>(i) * (button + 3 * f.theme.m().scale), 1 + button / 2};
        auto* action = widget.hitTest(p);
        CHECK(action && action != &widget);
        if (action) action->onMouseDown(f.ctx, {p, ui::MouseButton::Left});
    }
    CHECK(widget.onKey(f.ctx, {ui::keys::Return}));
    CHECK(notices == 1 && fs->calls == setupCalls);
}
