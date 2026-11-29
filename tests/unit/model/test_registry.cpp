// Q06/Q02 support: module registry, catalog IDs and persistence round trips, notifications (MOD-01).
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "motchi/model/demo_modules.h"
#include "motchi/model/fps_display.h"
#include "motchi/model/module_registry.h"
#include "motchi/model/notifications.h"
#include "motchi_test.h"

using namespace motchi;
using namespace motchi::app;

namespace {
std::vector<std::string> moduleIds(const ModuleRegistry& r) {
    std::vector<std::string> ids;
    for (const auto& m : r.modules()) ids.push_back(m->id());
    return ids;
}
std::vector<std::string> settingIds(const Module& m) {
    std::vector<std::string> ids;
    for (const auto& s : m.settings()) ids.push_back(s->id());
    return ids;
}
}  // namespace

TEST_CASE("catalog: exact stable module IDs, order and categories") {
    ModuleRegistry r;
    registerModules(r, {});
    const std::vector<std::string> expected = {
        "showcase", "sliders", "toggleOnly", "placeholderA",                                  // Combat
        "selection", "conditional", "placeholderB",                                           // Movement
        "fpsDisplay", "colors", "inputs", "placeholderC",                                     // Render
        "playerAlpha", "playerBeta", "playerGamma", "playerDelta", "playerEpsilon", "playerZeta",  // Player
        "example01", "example02", "example03", "example04", "example05", "example06", "example07",
        "example08", "example09", "example10", "example11", "example12", "example13", "example14",
        "example15", "example16", "example17", "example18",                                   // World
        "clickgui", "notifications", "presets"};                                              // Client
    CHECK(moduleIds(r) == expected);
    CHECK(r.inCategory(Category::Combat).size() == 4);
    CHECK(r.inCategory(Category::Movement).size() == 3);
    CHECK(r.inCategory(Category::Render).size() == 4);
    CHECK(r.inCategory(Category::Player).size() == 6);
    CHECK(r.inCategory(Category::World).size() == 18);
    CHECK(r.inCategory(Category::Client).size() == 3);
    CHECK(r.find("fpsDisplay")->hud());
    CHECK(!r.find("showcase")->hud());
}

TEST_CASE("catalog: exact setting IDs of the modules other code reads") {
    ModuleRegistry r;
    registerModules(r, {});
    CHECK(settingIds(*r.find("showcase")) ==
          (std::vector<std::string>{"toggle", "slider", "range", "mode", "flags", "color", "label", "group", "bind"}));
    CHECK(settingIds(*r.find("sliders")) ==
          (std::vector<std::string>{"count", "factor", "opacity", "distance", "delay", "bind"}));
    CHECK(settingIds(*r.find("clickgui")) ==
          (std::vector<std::string>{"accent", "scale", "backdrop", "animationSpeed", "fpsLimit", "tooltips",
                                    "resetLayout"}));
    CHECK(settingIds(*r.find("notifications")) ==
          (std::vector<std::string>{"enabled", "moduleToggles", "duration", "test"}));
    CHECK(settingIds(*r.find("presets")) == (std::vector<std::string>{"manager"}));
    CHECK(settingIds(*r.find("fpsDisplay")) ==
          (std::vector<std::string>{"scale", "textColor", "background", "position", "bind"}));
    // The development performance monitor is not part of the package catalog.
    CHECK(r.findSetting("clickgui", "perfMonitor") == nullptr);
    CHECK(r.findSetting("clickgui", "fpsLimit") != nullptr);  // overlay redraw cap: a UI setting, not game FPS
    CHECK(std::string(client_ids::kClickGui) == "clickgui");
    static_assert(client_ids::kClickGuiOpenKey == 229);
}

TEST_CASE("catalog: client actions are wired and Client modules are not toggleable") {
    int reset = 0, test = 0;
    ClientActions actions;
    actions.resetLayout = [&] { ++reset; };
    actions.sendTestNotification = [&] { ++test; };
    ModuleRegistry r;
    registerModules(r, actions);
    static_cast<ActionSetting*>(r.findSetting("clickgui", "resetLayout"))->run();
    static_cast<ActionSetting*>(r.findSetting("notifications", "test"))->run();
    CHECK(reset == 1 && test == 1);
    for (const char* id : {"clickgui", "notifications", "presets"}) {
        Module* m = r.find(id);
        CHECK(m && !m->toggleable() && !m->enabled());
        m->setEnabled(true);
        CHECK(!m->enabled());
        CHECK(!m->hasBind());
    }
}

TEST_CASE("registry: duplicate and invalid module IDs are programming errors") {
    ModuleRegistry r;
    r.add("one", "One", "", Category::World);
    auto throws = [&](const char* id, Category c) {
        try {
            r.add(id, "x", "", c);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    CHECK(throws("one", Category::World));
    CHECK(throws("two words", Category::World));
    CHECK(throws("apiToken", Category::World));
    CHECK(throws("ok", Category::Count));
    CHECK(r.modules().size() == 1);
}

TEST_CASE("registry: enabled defaults, key handling, revisions") {
    ModuleRegistry r;
    registerModules(r, {});
    CHECK(r.find("fpsDisplay")->enabled() && r.find("fpsDisplay")->enabledByDefault());
    CHECK(!r.find("showcase")->enabled());

    Module* m = r.find("toggleOnly");
    CHECK(m->hasBind() && m->bind().key() == 0);
    m->bind().set(44);
    const uint64_t rev = r.revision();
    std::vector<Module*> hit = r.handleKey(44);
    CHECK(hit.size() == 1 && hit[0] == m && m->enabled());
    CHECK(r.revision() == rev + 1);
    CHECK(r.handleKey(0).empty());   // unbound keys never toggle
    CHECK(r.handleKey(-1).empty());
    CHECK(r.handleKey(300).empty());
    r.handleKey(44);
    CHECK(!m->enabled());

    // A module added but not finalized has no bind and is skipped, not dereferenced.
    ModuleRegistry raw;
    raw.add("m", "M", "", Category::World);
    CHECK(raw.handleKey(5).empty());
}

TEST_CASE("registry: batch notifications nest and never underflow") {
    ModuleRegistry r;
    registerModules(r, {});
    int calls = 0;
    Module* last = reinterpret_cast<Module*>(1);
    r.setListener([&](Module* m, Setting*) {
        ++calls;
        last = m;
    });
    auto* flag = static_cast<BoolSetting*>(r.findSetting("showcase", "toggle"));
    r.beginBatch();
    r.beginBatch();
    flag->set(false);
    r.find("toggleOnly")->setEnabled(true);
    r.endBatch();
    CHECK(calls == 0 && r.inBatch());
    r.endBatch();
    CHECK(calls == 1 && last == nullptr && !r.inBatch());  // one batched notification, module null
    r.endBatch();                                          // unbalanced: ignored
    CHECK(calls == 1 && !r.inBatch());
    r.beginBatch();
    r.endBatch();  // nothing changed: no notification
    CHECK(calls == 1);
    flag->set(true);
    CHECK(calls == 2 && last == r.find("showcase"));
}

TEST_CASE("registry: save/load round trip is exact and defaults restore") {
    ModuleRegistry a;
    registerModules(a, {});
    const std::string defaults = json::write(a.save());

    static_cast<NumberSetting*>(a.findSetting("sliders", "factor"))->set(3.2);
    static_cast<RangeSetting*>(a.findSetting("sliders", "delay"))->set(10, 300);
    static_cast<MultiChoiceSetting*>(a.findSetting("showcase", "flags"))->setMask(0b1010);
    static_cast<ColorSetting*>(a.findSetting("showcase", "color"))->set(Color::rgb(0x112233, 17));
    static_cast<TextSetting*>(a.findSetting("showcase", "label"))->set("h\xC3\xA9llo");
    static_cast<KeybindSetting*>(a.findSetting("inputs", "secondary"))->set(77);
    a.find("placeholderA")->setEnabled(true);
    a.find("fpsDisplay")->setEnabled(false);
    static_cast<NumberSetting*>(a.findSetting("fpsDisplay", "scale"))->set(3.5);
    static_cast<ChoiceSetting*>(a.findSetting("fpsDisplay", "position"))->set(3);
    const std::string changed = json::write(a.save());
    CHECK(changed != defaults);

    ModuleRegistry b;
    registerModules(b, {});
    b.load(*json::parse(changed));
    CHECK(json::write(b.save()) == changed);  // byte-exact round trip
    CHECK(!b.find("fpsDisplay")->enabled());
    CHECK(static_cast<NumberSetting*>(b.findSetting("sliders", "factor"))->value() == 3.2);

    // Loading an empty document leaves untouched modules alone; a module record without members restores defaults.
    b.load(*json::parse("{}"));
    CHECK(json::write(b.save()) == changed);
    b.load(*json::parse(R"({"fpsDisplay":{},"sliders":{}})"));
    CHECK(b.find("fpsDisplay")->enabled());  // absent "enabled" means the module's default, which is on
    CHECK(static_cast<NumberSetting*>(b.findSetting("sliders", "factor"))->value() == 1.25);
    CHECK(static_cast<NumberSetting*>(b.findSetting("fpsDisplay", "scale"))->value() == 2.0);
    CHECK(b.find("placeholderA")->enabled());  // not mentioned: untouched

    // Hostile values load as defaults, never as out-of-range state.
    b.load(*json::parse(
        R"({"sliders":{"enabled":"yes","settings":{"count":1e99,"factor":"x","opacity":-5,"distance":[9],"delay":{}}}})"));
    CHECK(!b.find("sliders")->enabled());
    CHECK(static_cast<NumberSetting*>(b.findSetting("sliders", "count"))->value() == 64);
    CHECK(static_cast<NumberSetting*>(b.findSetting("sliders", "factor"))->value() == 1.25);
    CHECK(static_cast<NumberSetting*>(b.findSetting("sliders", "opacity"))->value() == 0);
}

TEST_CASE("registry: search matches names case-insensitively") {
    ModuleRegistry r;
    registerModules(r, {});
    CHECK(r.find("showcase")->matches("SHOW"));
    CHECK(r.find("showcase")->matches(""));
    CHECK(!r.find("showcase")->matches("sliders"));
    CHECK(r.find("fpsDisplay")->matches("fps d"));
}

TEST_CASE("notifications: bounded, replace-on-repeat, sanitised, expiry") {
    NotificationCenter n;
    for (int i = 0; i < 20; ++i) n.push("T" + std::to_string(i), "m", i, 1.0);
    CHECK(n.items().size() == NotificationCenter::kMaxVisible);
    CHECK(n.items().back().title == "T19");
    CHECK(n.items().front().id < n.items().back().id);

    NotificationCenter r;
    r.push("Same", "one", 0, 2.0);
    r.push("Same", "two", 0.5, 2.0);
    CHECK(r.items().size() == 1 && r.items()[0].message == "two");
    CHECK(r.items()[0].duration == 2.0 + NotificationCenter::kEnterSeconds);
    r.push("Other", "x", 0.6, 2.0);
    CHECK(r.items().size() == 2);

    NotificationCenter t;
    t.push(std::string(200, 'x'), std::string(300, 'y'), 0, 1);
    CHECK(t.items()[0].title.size() == NotificationCenter::kMaxTitleBytes);
    CHECK(t.items()[0].message.size() == NotificationCenter::kMaxMessageBytes);

    // Truncation lands on a code point boundary: 62 ASCII bytes then a two-byte character would need 64.
    NotificationCenter u;
    u.push(std::string(62, 'a') + "\xC3\xA9", "m", 0, 1);
    CHECK(u.items()[0].title == std::string(62, 'a'));
    NotificationCenter v;
    v.push("bad\xFF" "x", "tab\there\nnl", 0, 1);
    CHECK(v.items()[0].title == "bad\xEF\xBF\xBD" "x");
    CHECK(v.items()[0].message == "tab here nl");

    NotificationCenter d;
    d.push("a", "", 0, 100.0);
    CHECK(d.items()[0].duration == NotificationCenter::kMaxDuration);
    d.push("b", "", 0, 0.0);
    CHECK(d.items()[1].duration == NotificationCenter::kMinDuration);
    d.push("c", "", 0, std::numeric_limits<double>::infinity());
    CHECK(d.items()[2].duration == 2.5);
    const size_t before = d.items().size();
    d.push("nan", "", std::numeric_limits<double>::quiet_NaN(), 1);
    CHECK(d.items().size() == before);

    NotificationCenter e;
    e.push("x", "", 0, 1.0);
    CHECK(e.transitioning(0.1));
    CHECK(!e.transitioning(0.5));
    CHECK(e.transitioning(1.2));  // exit animation
    CHECK(e.update(1.0) && e.active());
    CHECK(!e.update(1.0 + NotificationCenter::kExitSeconds + 0.01) && !e.active());
    e.push("y", "", 5, 1.0);
    CHECK(e.update(std::numeric_limits<double>::quiet_NaN()));  // ignored
    e.clear();
    CHECK(!e.active());
}

MOTCHI_TEST_MAIN()
