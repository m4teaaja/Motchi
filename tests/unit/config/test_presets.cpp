// Q06: presets (safe names, round trip, recoverable overwrite/delete, bounds, future/corrupt presets) and input
// or changes during a preset apply (MOD-02). Inline mode; the mailbox is used where the asynchronous gap matters.
#include <string>

#include "motchi/config/config_store.h"
#include "../model/motchi_test.h"
#include "test_support.h"

using namespace motchi;
using namespace motchi::app;
using namespace motchi::test;

namespace {

struct Reg {
    ModuleRegistry r;
    GuiState gui;
    Reg() { registerModules(r, {}); }
    template <class T>
    T& get(const char* module, const char* setting) {
        return *static_cast<T*>(r.findSetting(module, setting));
    }
};

config::AtomicWriteOptions fast() {
    config::AtomicWriteOptions o;
    o.retryDelayMs = 0;
    return o;
}

std::unique_ptr<ConfigStore> openStore(const fs::path& root, std::shared_ptr<Mailbox> mailbox = nullptr) {
    return std::make_unique<ConfigStore>(rootOf(root), nullptr, std::move(mailbox), nullptr, fast());
}

bool save(ConfigStore& s, const std::string& name, const Reg& reg) {
    bool ok = false;
    s.savePresetAsync(name, reg.r, [&](bool r) { ok = r; });
    return ok;
}
std::optional<json::Value> load(ConfigStore& s, const std::string& name) {
    std::optional<json::Value> out;
    s.loadPresetAsync(name, [&](std::optional<json::Value> m) { out = std::move(m); });
    return out;
}
bool remove(ConfigStore& s, const std::string& name) {
    bool ok = false;
    s.deletePresetAsync(name, [&](bool r) { ok = r; });
    return ok;
}

}  // namespace

TEST_CASE("presets: round trip excludes Client modules and applies in one batch") {
    TempDir t("p1");
    auto store = openStore(t.root());
    Reg a;
    a.get<NumberSetting>("sliders", "count").set(33);
    a.get<MultiChoiceSetting>("showcase", "flags").setMask(0b1000);
    a.r.find("placeholderA")->setEnabled(true);
    a.get<NumberSetting>("clickgui", "scale").set(1.75);  // a Client setting: not part of a preset
    CHECK(save(*store, "PvP 1", a));
    CHECK(store->listPresets() == std::vector<std::string>{"PvP 1"});

    const std::string file = readAll(t.root() / "presets" / "PvP 1.json");
    CHECK(contains(file, "\"version\": 1") && contains(file, "\"sliders\"") && !contains(file, "\"clickgui\"") &&
          !contains(file, "\"notifications\"") && !contains(file, "\"presets\"") && !contains(file, "\"gui\""));

    auto modules = load(*store, "PvP 1");
    CHECK(modules.has_value());
    Reg b;
    int notes = 0;
    b.r.setListener([&](Module*, Setting*) { ++notes; });
    const size_t applied = ConfigStore::applyPreset(*modules, b.r);
    CHECK(applied == 35);  // every non-Client module
    CHECK(notes == 1);      // a single batched notification
    CHECK(b.get<NumberSetting>("sliders", "count").value() == 33);
    CHECK(b.get<MultiChoiceSetting>("showcase", "flags").mask() == 0b1000);
    CHECK(b.r.find("placeholderA")->enabled());
    CHECK(b.get<NumberSetting>("clickgui", "scale").value() == 1.0);  // Client settings untouched
    CHECK(!fileExists(t.root() / "config.json"));                          // presets never write the live config
}

TEST_CASE("presets: Client modules in preset data are ignored on apply") {
    TempDir t("p2");
    writeAll(t.root() / "presets" / "Sneaky.json",
             R"({"version":1,"modules":{"clickgui":{"settings":{"scale":2}},"notifications":{"settings":{"enabled":false}},
                 "sliders":{"settings":{"count":5}}}})");
    auto store = openStore(t.root());
    auto modules = load(*store, "Sneaky");
    CHECK(modules.has_value());
    Reg reg;
    CHECK(ConfigStore::applyPreset(*modules, reg.r) == 1);
    CHECK(reg.get<NumberSetting>("clickgui", "scale").value() == 1.0);
    CHECK(reg.get<BoolSetting>("notifications", "enabled").value());
    CHECK(reg.get<NumberSetting>("sliders", "count").value() == 5);
}

TEST_CASE("presets: unsafe names never reach the file system") {
    TempDir t("p3");
    auto store = openStore(t.root());
    Reg reg;
    const std::string before = [&] {
        std::string s;
        for (const auto& n : fileNames(t.path())) s += n + ";";
        return s;
    }();
    for (const std::string& bad :
         {std::string("../evil"), std::string("..\\evil"), std::string("a/b"), std::string("a\\b"), std::string("CON"),
          std::string("nul"), std::string(""), std::string(33, 'a'), std::string("a.b"), std::string("C:evil"),
          std::string(" lead"), std::string("trail "), std::string("caf\xC3\xA9"), std::string("x\0y", 3)}) {
        CHECK(!save(*store, bad, reg));
        CHECK(!load(*store, bad).has_value());
        CHECK(!remove(*store, bad));
    }
    CHECK(fileNames(t.root() / "presets").empty());
    CHECK(!fileExists(t.path() / "evil.json") && !fileExists(t.root() / "evil.json") && !fileExists(t.root() / "presets" / "evil.json"));
    std::string after;
    for (const auto& n : fileNames(t.path())) after += n + ";";
    CHECK(after == before);
    CHECK(store->status() == StoreStatus::InvalidName);
}

TEST_CASE("presets: overwrite and delete keep a recoverable .bak and leave the list") {
    TempDir t("p4");
    auto store = openStore(t.root());
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(1);
    CHECK(save(*store, "Mine", reg));
    const std::string first = readAll(t.root() / "presets" / "Mine.json");
    CHECK(!fileExists(t.root() / "presets" / "Mine.json.bak"));
    reg.get<NumberSetting>("sliders", "count").set(2);
    CHECK(save(*store, "Mine", reg));
    CHECK(readAll(t.root() / "presets" / "Mine.json.bak") == first);  // the overwritten version is recoverable
    const std::string second = readAll(t.root() / "presets" / "Mine.json");
    CHECK(second != first);

    CHECK(store->listPresets() == std::vector<std::string>{"Mine"});  // .bak files are not presets
    CHECK(remove(*store, "Mine"));
    CHECK(store->listPresets().empty());
    CHECK(!fileExists(t.root() / "presets" / "Mine.json"));
    CHECK(readAll(t.root() / "presets" / "Mine.json.bak") == second);  // deleting is a move, not destruction
    CHECK(!remove(*store, "Mine") && store->status() == StoreStatus::NotFound);
    CHECK(!load(*store, "Mine").has_value());
}

TEST_CASE("presets: the list is sorted, bounded and case-insensitive on disk") {
    TempDir t("p5");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(save(*store, "beta", reg) && save(*store, "Alpha", reg) && save(*store, "alpha2", reg));
    CHECK(store->listPresets() == (std::vector<std::string>{"Alpha", "alpha2", "beta"}));
    CHECK(save(*store, "ALPHA", reg));  // same file on NTFS: an overwrite, not a second preset
    CHECK(store->listPresets().size() == 3);

    TempDir u("p5b");
    auto many = openStore(u.root());
    for (size_t i = 0; i < config::kMaxPresets; ++i)
        writeAll(u.root() / "presets" / ("p" + std::to_string(1000 + i) + ".json"), R"({"version":1,"modules":{}})");
    CHECK(many->listPresets().size() == config::kMaxPresets);
    CHECK(!save(*many, "overflow", reg) && many->status() == StoreStatus::TooManyPresets);
    CHECK(!fileExists(u.root() / "presets" / "overflow.json"));
    CHECK(save(*many, "p1000", reg));  // overwriting an existing preset is still allowed
}

TEST_CASE("presets: future-schema, corrupt and oversized presets are reported absent and never modified") {
    TempDir t("p6");
    const std::string future = R"({"version":5,"modules":{"sliders":{"settings":{"count":9}}}})";
    writeAll(t.root() / "presets" / "Future.json", future);
    writeAll(t.root() / "presets" / "Broken.json", "{\"version\":1,\"modules\":{");
    writeAll(t.root() / "presets" / "Huge.json", std::string(config::kMaxConfigBytes + 1, ' '));
    writeAll(t.root() / "presets" / "NoModules.json", R"({"version":1})");
    writeAll(t.root() / "presets" / "Legacy.json", R"({"modules":{"sliders":{"settings":{"count":9}}}})");  // no version: v1
    auto store = openStore(t.root());
    CHECK(store->listPresets().size() == 5);
    CHECK(!load(*store, "Future").has_value());
    CHECK(!load(*store, "Broken").has_value());
    CHECK(!load(*store, "Huge").has_value());
    CHECK(!load(*store, "NoModules").has_value());
    CHECK(readAll(t.root() / "presets" / "Future.json") == future);
    CHECK(readAll(t.root() / "presets" / "Broken.json") == "{\"version\":1,\"modules\":{");
    auto legacy = load(*store, "Legacy");
    CHECK(legacy.has_value());
    Reg reg;
    ConfigStore::applyPreset(*legacy, reg.r);
    CHECK(reg.get<NumberSetting>("sliders", "count").value() == 9);
}

TEST_CASE("input during preset apply: the asynchronous gap, user edits and listeners") {
    TempDir t("p7");
    writeAll(t.root() / "presets" / "P.json",
             R"({"version":1,"modules":{"sliders":{"enabled":true,"settings":{"count":50,"factor":2.5}}}})");
    auto mailbox = std::make_shared<Mailbox>();
    auto store = openStore(t.root(), mailbox);
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(20);

    int listenerCalls = 0;
    reg.r.setListener([&](Module*, Setting*) { ++listenerCalls; });

    const json::Value before = ConfigStore::snapshot(reg.r, reg.gui);  // a save in flight while the preset loads
    bool delivered = false;
    store->loadPresetAsync("P", [&](std::optional<json::Value> modules) {
        delivered = true;
        if (modules) ConfigStore::applyPreset(*modules, reg.r);
    });
    CHECK(!delivered);  // the result waits in the mailbox for the owner thread

    // The user keeps working while the preset is in flight.
    reg.get<NumberSetting>("sliders", "count").set(21);
    reg.r.find("placeholderA")->setEnabled(true);
    reg.get<NumberSetting>("clickgui", "scale").set(1.25);
    const uint64_t revision = reg.r.revision();
    listenerCalls = 0;

    CHECK(mailbox->drain() == 1 && delivered);
    CHECK(reg.get<NumberSetting>("sliders", "count").value() == 50);  // the preset's module is replaced wholesale
    CHECK(reg.get<NumberSetting>("sliders", "factor").value() == 2.5);
    CHECK(reg.r.find("sliders")->enabled());
    CHECK(reg.r.find("placeholderA")->enabled());                      // modules the preset does not mention keep the edit
    CHECK(reg.get<NumberSetting>("clickgui", "scale").value() == 1.25);  // Client settings are never part of a preset
    CHECK(listenerCalls == 1);                                          // one batched notification for the whole apply
    CHECK(reg.r.revision() > revision);

    // A snapshot built before the apply still holds the pre-apply values; one built after holds the preset.
    Reg old;
    CHECK(old.get<NumberSetting>("sliders", "count").value() == 12);
    const json::Value after = ConfigStore::snapshot(reg.r, reg.gui);
    CHECK(json::write(before) != json::write(after));
    CHECK(before.find("modules")->find("sliders")->find("settings")->find("count")->asNumber() == 20);
    CHECK(after.find("modules")->find("sliders")->find("settings")->find("count")->asNumber() == 50);
}

TEST_CASE("input during preset apply: a listener that edits settings does not recurse or tear the apply") {
    Reg reg;
    int calls = 0;
    reg.r.setListener([&](Module* m, Setting*) {
        ++calls;
        if (m == nullptr && calls == 1) reg.r.find("toggleOnly")->setEnabled(true);  // reacts to the batch end
    });
    const auto preset = json::parse(R"({"sliders":{"settings":{"count":7}},"toggleOnly":{"enabled":false}})");
    ConfigStore::applyPreset(*preset, reg.r);
    CHECK(calls == 2);  // the batched notification, then the listener's own change
    CHECK(reg.get<NumberSetting>("sliders", "count").value() == 7);
    CHECK(reg.r.find("toggleOnly")->enabled());  // the listener ran after the apply finished, so it wins
    CHECK(!reg.r.inBatch());

    // An empty apply and a repeated identical apply are silent.
    calls = 0;
    ConfigStore::applyPreset(*json::parse("{}"), reg.r);
    CHECK(calls == 0);
    ConfigStore::applyPreset(*json::parse(R"({"sliders":{"settings":{"count":7}}})"), reg.r);
    CHECK(calls == 0);
}

TEST_CASE("late replies: a closed mailbox drops the preset result and leaves the registry alone") {
    TempDir t("p8");
    writeAll(t.root() / "presets" / "P.json", R"({"version":1,"modules":{"sliders":{"settings":{"count":50}}}})");
    auto mailbox = std::make_shared<Mailbox>();
    auto store = openStore(t.root(), mailbox);
    Reg reg;
    bool called = false;
    store->loadPresetAsync("P", [&](std::optional<json::Value>) { called = true; });
    mailbox->close();  // the owner (GUI) goes away before the result is delivered
    CHECK(mailbox->drain() == 0 && !called);
    store->listPresetsAsync([&](std::vector<std::string>) { called = true; });
    bool saved = true;
    store->savePresetAsync("Q", reg.r, [&](bool) { saved = false; });
    CHECK(!called && saved);
    CHECK(mailbox->dropped() >= 1);
    CHECK(fileExists(t.root() / "presets" / "Q.json"));  // the work itself still completed; only the reply was dropped
}

MOTCHI_TEST_MAIN()
