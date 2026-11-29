// Q06/Q02 support: typed settings, validators, clamps and native IDs (MOD-01).
// Test cases are independently authored; reference A's tests were consulted for behaviour only.
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include "motchi/model/ids.h"
#include "motchi/model/module_registry.h"
#include "motchi_test.h"

using namespace motchi;
using namespace motchi::app;

namespace {
bool throwsInvalid(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}
}  // namespace

TEST_CASE("ids: grammar, length and reserved credential words") {
    CHECK(isValidId("showcase"));
    CHECK(isValidId("a"));
    CHECK(isValidId("player_Alpha_2"));
    CHECK(isValidId(std::string(48, 'a')));
    CHECK(!isValidId(std::string(49, 'a')));
    CHECK(!isValidId(""));
    CHECK(!isValidId("1abc"));
    CHECK(!isValidId("_abc"));
    CHECK(!isValidId("with space"));
    CHECK(!isValidId("dash-ed"));
    CHECK(!isValidId("dot.ted"));
    CHECK(!isValidId("../evil"));
    CHECK(!isValidId("caf\xC3\xA9"));
    CHECK(!isValidId(std::string("a\0b", 3)));
    // Credential, trust and origin names never become configuration keys.
    CHECK(!isValidId("password"));
    CHECK(!isValidId("userPassword"));
    CHECK(!isValidId("API_TOKEN"));
    CHECK(!isValidId("clientSecret"));
    CHECK(!isValidId("credentials"));
    CHECK(!isValidId("apiKey"));
    CHECK(!isValidId("serviceOrigin"));
    CHECK(!isValidId("trustState"));
    CHECK(isValidId("bind"));
    CHECK(isValidId("keybind"));
}

TEST_CASE("bool: set, notifications only on change, load falls back to the default") {
    ModuleRegistry r;
    Module& m = r.add("m", "M", "", Category::Combat);
    auto& b = m.add<BoolSetting>("flag", "Flag", "", true);
    r.finalize();
    int notes = 0;
    r.setListener([&](Module*, Setting*) { ++notes; });
    b.set(true);
    CHECK(notes == 0 && r.revision() == 0);
    b.set(false);
    CHECK(notes == 1 && r.revision() == 1 && !b.value());
    b.load(json::Value(true));
    CHECK(b.value());
    b.load(json::Value("yes"));  // wrong type: default
    CHECK(b.value());
    b.set(false);
    b.load(json::Value(nullptr));
    CHECK(b.value());
    CHECK(b.save().asBool() == true);
}

TEST_CASE("number: clamp, quantise, non-finite and sane bounds") {
    NumberSetting n("n", "N", "", 4.5, 0.0, 10.0, 0.1, 1);
    CHECK(n.value() == 4.5);
    n.set(100);
    CHECK(n.value() == 10.0);
    n.set(-5);
    CHECK(n.value() == 0.0);
    n.set(7.34);
    CHECK(std::fabs(n.value() - 7.3) < 1e-9);
    n.set(0.1 * 73);  // binary noise is removed
    CHECK(n.value() == 7.3);
    n.set(std::numeric_limits<double>::quiet_NaN());
    CHECK(n.value() == 0.0);
    n.set(std::numeric_limits<double>::infinity());
    CHECK(n.value() == 0.0);  // a non-finite value never reaches the range; it becomes the minimum
    n.load(json::Value("text"));
    CHECK(n.value() == 4.5);  // wrong type: default
    n.load(json::Value(1e300));
    CHECK(n.value() == 10.0);
    CHECK(n.format(2.0) == "2.0");

    // Hostile constructor arguments are normalised instead of tripping std::clamp's precondition.
    NumberSetting swapped("s", "S", "", 5, 10, 0, 1);
    CHECK(swapped.min() == 0 && swapped.max() == 10 && swapped.value() == 5);
    NumberSetting badStep("b", "B", "", 5, 0, 10, -3, 99);
    CHECK(badStep.step() == 0 && badStep.decimals() == 6);
    badStep.set(3.14159);
    CHECK(std::fabs(badStep.value() - 3.14159) < 1e-9);
    NumberSetting nanBounds("x", "X", "", 1, std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::infinity(), 1);
    CHECK(std::isfinite(nanBounds.min()) && std::isfinite(nanBounds.max()));
    NumberSetting defOut("d", "D", "", 99, 0, 10, 1);
    CHECK(defOut.value() == 10 && defOut.save().asNumber() == 10);
}

TEST_CASE("number: formatter and commit-on-release metadata") {
    NumberSetting n("n", "N", "", 1.5, 0.5, 2.0, 0.05, 2, "x");
    CHECK(n.format(1.5) == "1.50x");
    n.setFormatter([](double v) { return "<" + std::to_string(static_cast<int>(v)) + ">"; });
    CHECK(n.format(1.5) == "<1>");
    CHECK(!n.commitsOnRelease());
    n.commitOnRelease();
    CHECK(n.commitsOnRelease());
}

TEST_CASE("range: ordered, clamped, strict load shape") {
    RangeSetting r("r", "R", "", 2, 6, 0, 10, 0.5);
    CHECK(r.low() == 2 && r.high() == 6);
    r.set(8, 3);
    CHECK(r.low() == 3 && r.high() == 8);
    r.set(-4, 400);
    CHECK(r.low() == 0 && r.high() == 10);
    json::Value saved = r.save();
    CHECK(saved.items().size() == 2);
    r.reset();
    CHECK(r.low() == 2 && r.high() == 6);
    json::Value bad = json::Value::array();
    bad.push(1);
    r.load(bad);  // wrong length: default
    CHECK(r.low() == 2 && r.high() == 6);
    r.load(json::Value("nope"));
    CHECK(r.low() == 2 && r.high() == 6);
    json::Value ok = json::Value::array();
    ok.push(9);
    ok.push(1);
    r.load(ok);
    CHECK(r.low() == 1 && r.high() == 9);
    RangeSetting unordered("u", "U", "", 9, 1, 0, 10, 1);  // constructor orders its default
    CHECK(unordered.low() == 1 && unordered.high() == 9);
}

TEST_CASE("choice: index clamp, unknown names fall back, empty option lists") {
    ChoiceSetting c("c", "C", "", {"Alpha", "Bravo", "Charlie"}, 1);
    CHECK(c.index() == 1 && c.current() == "Bravo" && c.is("Bravo"));
    c.set(99);
    CHECK(c.index() == 2);
    c.load(json::Value("Alpha"));
    CHECK(c.index() == 0);
    c.load(json::Value("Zulu"));
    CHECK(c.index() == 1);  // unknown: default
    c.load(json::Value(3));
    CHECK(c.index() == 1);
    CHECK(c.save().asString() == "Bravo");

    ChoiceSetting empty("e", "E", "", {}, 7);
    CHECK(empty.options().size() == 1 && empty.current() == "None");  // never indexes an empty list
    ChoiceSetting high("h", "H", "", {"a", "b"}, 50);
    CHECK(high.index() == 1);

    c.set(2);
    c.setOptions({"Charlie", "Delta"});
    CHECK(c.current() == "Charlie");  // keeps the current option when still present
    c.setOptions({"X"});
    CHECK(c.index() == 0);
    c.setOptions({});
    CHECK(c.options().size() == 1);
}

TEST_CASE("multichoice: mask limits, option cap, load by name") {
    MultiChoiceSetting m("m", "M", "", {"N", "E", "S", "W"}, 0b0101);
    CHECK(m.mask() == 0b0101 && m.selected(0) && !m.selected(1) && m.selected(2));
    m.setMask(~uint64_t{0});
    CHECK(m.mask() == 0b1111);
    m.toggle(1);
    CHECK(!m.selected(1));
    m.toggle(99);  // out of range: ignored
    CHECK(m.mask() == 0b1101);
    CHECK(m.summary() == "3 selected");
    m.setMask(0);
    CHECK(m.summary() == "None");
    m.setMask(0b0010);
    CHECK(m.summary() == "E");
    m.setMask(0b1111);
    CHECK(m.summary() == "All");

    json::Value names = json::Value::array();
    names.push("W");
    names.push("bogus");
    names.push("N");
    m.load(names);
    CHECK(m.mask() == 0b1001);
    json::Value saved = m.save();
    CHECK(saved.items().size() == 2 && saved.items()[0].asString() == "N" && saved.items()[1].asString() == "W");
    m.load(json::Value(3));
    CHECK(m.mask() == 0b0101);  // wrong type: default

    std::vector<std::string> many;
    for (int i = 0; i < 100; ++i) many.push_back("o" + std::to_string(i));
    MultiChoiceSetting capped("c", "C", "", many, ~uint64_t{0});
    CHECK(capped.options().size() == MultiChoiceSetting::kMaxOptions);
    CHECK(capped.mask() == ~uint64_t{0});
    MultiChoiceSetting stray("s", "S", "", {"a", "b"}, 0xFF);
    CHECK(stray.mask() == 0b11);  // default bits beyond the options are cleared
}

TEST_CASE("color: alpha policy, hex load, default fallback") {
    ColorSetting rgba("c", "C", "", Color::rgb(0x5B2CEB, 200));
    CHECK(rgba.value().a == 200 && rgba.hasAlpha());
    CHECK(rgba.save().asString() == "#5B2CEBC8");
    rgba.load(json::Value("#11223344"));
    CHECK(rgba.value() == Color::rgba(0x11223344));
    rgba.load(json::Value("not a color"));
    CHECK(rgba.value().a == 200);  // back to the default
    rgba.load(json::Value(12));
    CHECK(rgba.value() == Color::rgb(0x5B2CEB, 200));

    ColorSetting opaque("o", "O", "", Color::rgb(0xE5484D, 10), false);
    CHECK(opaque.value().a == 255);  // alpha-less settings are always opaque, even for their default
    opaque.set(Color::rgb(0x010203, 5));
    CHECK(opaque.value().a == 255);
    opaque.load(json::Value("#AABBCC11"));
    CHECK(opaque.value().a == 255 && opaque.save().asString() == "#AABBCC");
}

TEST_CASE("keybind: valid range, normalisation, strict load") {
    KeybindSetting k("k", "K", "", 0);
    k.set(229);
    CHECK(k.key() == 229);
    k.set(511);
    CHECK(k.key() == 511);
    k.set(512);
    CHECK(k.key() == 0);
    k.set(-7);
    CHECK(k.key() == 0);
    k.load(json::Value(44));
    CHECK(k.key() == 44);
    k.load(json::Value(1e12));  // never converted to int
    CHECK(k.key() == 0);
    k.load(json::Value(12.5));
    CHECK(k.key() == 0);
    k.load(json::Value("44"));
    CHECK(k.key() == 0);
    KeybindSetting bad("b", "B", "", 9999);
    CHECK(bad.key() == 0);
}

TEST_CASE("text: code point clamp, UTF-8 safety, rejected input") {
    TextSetting t("t", "T", "", "Motchi", 4);
    CHECK(t.value() == "Motc");
    t.set("caf\xC3\xA9s");  // 5 code points, the clamp must not split the two-byte e-acute
    CHECK(t.value() == "caf\xC3\xA9");
    t.set("\xF0\x9F\x98\x80\xF0\x9F\x98\x80\xF0\x9F\x98\x80\xF0\x9F\x98\x80\xF0\x9F\x98\x80");
    CHECK(t.value().size() == 16);  // four whole emoji
    const std::string before = t.value();
    t.set("bad\xC0\x80");  // overlong: refused, value unchanged
    CHECK(t.value() == before);
    t.set(std::string("a\0b", 3));
    CHECK(t.value() == before);
    t.set("\xED\xA0\x80");  // surrogate
    CHECK(t.value() == before);
    t.load(json::Value(5));
    CHECK(t.value() == "Motc");  // wrong type: default
    t.load(json::Value("ok"));
    CHECK(t.value() == "ok");
    t.load(json::Value(std::string("x\0y", 3)));
    CHECK(t.value() == "Motc");

    TextSetting capped("c", "C", "", "", 100000);
    CHECK(capped.maxLength() == TextSetting::kMaxLengthCap);
    TextSetting badDefault("b", "B", "", "\xFF\xFE", 8);
    CHECK(badDefault.value().empty());
}

TEST_CASE("group: nested persistence, reset, duplicate and invalid IDs") {
    ModuleRegistry r;
    Module& m = r.add("mod", "Mod", "", Category::Movement);
    auto& g = m.add<GroupSetting>("grp", "G", "");
    auto& inner = g.add<BoolSetting>("inner", "I", "", false);
    auto& deep = g.add<GroupSetting>("deep", "D", "");
    auto& n = deep.add<NumberSetting>("n", "N", "", 3, 0, 9, 1, 0);
    r.finalize();
    inner.set(true);
    n.set(8);
    const json::Value saved = g.save();
    CHECK(saved.find("inner") && saved.find("inner")->asBool());
    CHECK(saved.find("deep") && saved.find("deep")->find("n")->asNumber() == 8);
    g.reset();
    CHECK(!inner.value() && n.value() == 3);
    g.load(saved);
    CHECK(inner.value() && n.value() == 8);
    g.load(json::Value(nullptr));  // not an object: every child back to its default
    CHECK(!inner.value() && n.value() == 3);

    CHECK(throwsInvalid([&] { g.add<BoolSetting>("inner", "dup", "", false); }));
    CHECK(throwsInvalid([&] { g.add<BoolSetting>("bad id", "x", "", false); }));
    CHECK(throwsInvalid([&] { m.add<BoolSetting>("grp", "dup", "", false); }));
    CHECK(throwsInvalid([&] { m.add<TextSetting>("token", "x", "", ""); }));
    CHECK(g.children().size() == 2);
}

TEST_CASE("action and presets settings are never persisted") {
    int ran = 0;
    ActionSetting a("a", "A", "", [&] { ++ran; });
    a.run();
    CHECK(ran == 1 && a.save().isNull());
    ActionSetting none("n", "N", "", nullptr);
    none.run();
    PresetsSetting p("p", "P", "");
    CHECK(p.save().isNull() && p.kind() == SettingKind::Presets);
    ModuleRegistry r;
    Module& m = r.add("mod", "Mod", "", Category::Client);
    m.setToggleable(false);
    m.add<ActionSetting>("act", "A", "", nullptr);
    m.add<BoolSetting>("flag", "F", "", true);
    r.finalize();
    const json::Value saved = m.save();
    CHECK(saved.find("settings")->find("act") == nullptr && saved.find("settings")->find("flag") != nullptr);
    CHECK(saved.find("enabled") == nullptr);  // Client modules carry no enabled state
}

TEST_CASE("conditions: visibleWhen follows sibling settings") {
    ModuleRegistry r;
    Module& m = r.add("c", "C", "", Category::Movement);
    auto& adv = m.add<BoolSetting>("advanced", "A", "", false);
    auto& extra = m.add<NumberSetting>("extra", "E", "", 1, 0, 2, 1, 0);
    extra.visibleWhen([&adv] { return adv.value(); });
    r.finalize();
    CHECK(extra.conditional() && !extra.visible());
    adv.set(true);
    CHECK(extra.visible());
    CHECK(adv.visible() && !adv.conditional());
}

MOTCHI_TEST_MAIN()
