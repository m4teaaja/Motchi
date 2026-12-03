// Q06: import of user-opted copies only: the original is never edited, duplicates are detected, future schemas and
// credential-like members are not imported (MOD-02).
#include <string>

#include "motchi/config/config_store.h"
#include "../model/motchi_test.h"
#include "test_support.h"

using namespace motchi;
using namespace motchi::app;
using namespace motchi::test;

namespace {

config::AtomicWriteOptions fast() {
    config::AtomicWriteOptions o;
    o.retryDelayMs = 0;
    return o;
}
std::unique_ptr<ConfigStore> openStore(const fs::path& root) {
    return std::make_unique<ConfigStore>(rootOf(root), nullptr, nullptr, nullptr, fast());
}

// A configuration as reference A's builds wrote it: no version member, GUI layout, a Client module.
const char* kLegacyCopy = R"({
  "gui": {"columns": {"combat": {"custom": true, "x": 10, "y": 20, "collapsed": false}}},
  "modules": {
    "sliders": {"enabled": true, "settings": {"count": 44, "factor": 3.5}},
    "showcase": {"enabled": false, "settings": {"toggle": false, "label": "imported"}},
    "clickgui": {"settings": {"scale": 1.5}}
  }
})";

struct Snapshot {
    std::string bytes;
    fs::file_time_type time;
    uintmax_t size;
};
Snapshot snap(const fs::path& p) { return {readAll(p), fs::last_write_time(p), fs::file_size(p)}; }
bool same(const Snapshot& a, const Snapshot& b) { return a.bytes == b.bytes && a.time == b.time && a.size == b.size; }

}  // namespace

TEST_CASE("import: a user copy becomes a new preset; the original and the live config are untouched") {
    TempDir t("i1");
    const fs::path copy = t.path() / "my-old-config-copy.json";
    writeAll(copy, kLegacyCopy);
    const Snapshot original = snap(copy);

    auto store = openStore(t.root());
    ModuleRegistry live;
    registerModules(live, {});
    GuiState gui;
    CHECK(store->writeNow(ConfigStore::snapshot(live, gui)));
    const std::string liveBefore = readAll(t.root() / "config.json");

    const ImportOutcome out = store->importNow(copy);
    CHECK(out.result == ImportResult::Imported);
    CHECK(out.presetName.rfind("Imported-", 0) == 0 && out.presetName.size() == 25);
    CHECK(config::isValidPresetName(out.presetName));
    CHECK(out.dropped == 0);
    CHECK(same(original, snap(copy)));                                  // bytes, size and timestamp identical
    CHECK(readAll(t.root() / "config.json") == liveBefore);              // the live configuration is not touched
    CHECK(store->listPresets() == std::vector<std::string>{out.presetName});

    // The preset applies like any other and carries the data, not the GUI layout.
    std::optional<json::Value> modules;
    store->loadPresetAsync(out.presetName, [&](std::optional<json::Value> m) { modules = std::move(m); });
    CHECK(modules.has_value());
    ModuleRegistry target;
    registerModules(target, {});
    ConfigStore::applyPreset(*modules, target);
    CHECK(static_cast<NumberSetting*>(target.findSetting("sliders", "count"))->value() == 44);
    CHECK(target.find("sliders")->enabled());
    CHECK(static_cast<TextSetting*>(target.findSetting("showcase", "label"))->value() == "imported");
    CHECK(static_cast<NumberSetting*>(target.findSetting("clickgui", "scale"))->value() == 1.0);  // Client: not applied
    CHECK(!contains(readAll(t.root() / "presets" / (out.presetName + ".json")), "\"gui\""));
}

TEST_CASE("import: a cancelled destination preflight never replaces an existing preset") {
    TempDir t("cancel-destination");
    const fs::path copy = t.path() / "copy.json";
    writeAll(copy, kLegacyCopy);
    auto fault = std::make_shared<FaultFs>();
    auto store = std::make_unique<ConfigStore>(rootOf(t.root()), nullptr, nullptr, fault, fast());

    const ImportOutcome first = store->importNow(copy);
    CHECK(first.result == ImportResult::Imported);
    const fs::path destination = t.root() / "presets" / (first.presetName + ".json");
    const std::string sentinel = "existing destination bytes must survive cancelled inspection";
    writeAll(destination, sentinel);
    const int replacesBefore = fault->count("replace ");
    const int writesBefore = fault->count("writeNew ");
    fault->add({Op::Read, 0, 1, config::IoCode::Cancelled, Mode::Fail, "Imported-"});

    const ImportOutcome cancelled = store->importNow(copy);
    CHECK(cancelled.result == ImportResult::Unreadable);
    CHECK(readAll(destination) == sentinel);
    CHECK(fault->count("replace ") == replacesBefore);
    CHECK(fault->count("writeNew ") == writesBefore);
}

TEST_CASE("import: identical content is detected, not duplicated") {
    TempDir t("i2");
    const fs::path copy = t.path() / "copy.json";
    writeAll(copy, kLegacyCopy);
    auto store = openStore(t.root());
    const ImportOutcome first = store->importNow(copy);
    CHECK(first.result == ImportResult::Imported);
    const std::string stored = readAll(t.root() / "presets" / (first.presetName + ".json"));

    const ImportOutcome again = store->importNow(copy);
    CHECK(again.result == ImportResult::Duplicate && again.presetName == first.presetName);
    CHECK(store->listPresets().size() == 1);
    CHECK(readAll(t.root() / "presets" / (first.presetName + ".json")) == stored);

    // Re-saved with a different member order, whitespace and an extra GUI block: same data, same preset.
    const fs::path reformatted = t.path() / "copy2.json";
    writeAll(reformatted,
             R"({"version":1,"gui":{},"modules":{"clickgui":{"settings":{"scale":1.5}},"showcase":{"enabled":false,"settings":{"toggle":false,"label":"imported"}},"sliders":{"enabled":true,"settings":{"count":44,"factor":3.5}}}})");
    const ImportOutcome other = store->importNow(reformatted);
    CHECK(other.result == ImportResult::Duplicate && other.presetName == first.presetName);  // canonical form
    CHECK(store->listPresets().size() == 1);

    // A different value is a different preset.
    const fs::path changed = t.path() / "copy3.json";
    std::string text = kLegacyCopy;
    text.replace(text.find("44"), 2, "45");
    writeAll(changed, text);
    const ImportOutcome third = store->importNow(changed);
    CHECK(third.result == ImportResult::Imported && third.presetName != first.presetName);
}

TEST_CASE("import: credential-like and unknown-shaped members are dropped") {
    TempDir t("i3");
    const fs::path copy = t.path() / "copy.json";
    writeAll(copy,
             R"({"version":1,"token":"T0K3N","modules":{
                 "sliders":{"enabled":true,"password":"p","settings":{"count":5,"apiToken":"x","serviceOrigin":"https://evil"}},
                 "bad id":{"settings":{"count":1}},
                 "apiKey":{"enabled":true},
                 "showcase":{"settings":{"group":{"inner":true,"secret":"s","deep":{"credentials":"c","ok":1}}}},
                 "notAnObject":5}})");
    auto store = openStore(t.root());
    const ImportOutcome out = store->importNow(copy);
    CHECK(out.result == ImportResult::Imported);
    CHECK(out.dropped >= 4);
    const std::string stored = readAll(t.root() / "presets" / (out.presetName + ".json"));
    for (const char* leak : {"T0K3N", "password", "apiToken", "evil", "bad id", "apiKey", "notAnObject", "secret", "credentials"})
        CHECK(!contains(stored, leak));
    CHECK(contains(stored, "\"count\": 5") && contains(stored, "\"inner\": true") && contains(stored, "\"ok\": 1"));
}

TEST_CASE("import: refusals leave everything as it was") {
    TempDir t("i4");
    auto store = openStore(t.root());
    const fs::path dir = t.path();
    auto write = [&](const char* name, const std::string& body) {
        writeAll(dir / name, body);
        return dir / name;
    };
    CHECK(store->importNow(write("future.json", R"({"version":9,"modules":{"sliders":{"settings":{"count":5}}}})")).result ==
          ImportResult::NewerVersion);
    CHECK(store->importNow(write("garbage.json", "not json")).result == ImportResult::Invalid);
    CHECK(store->importNow(write("array.json", "[1,2]")).result == ImportResult::Invalid);
    CHECK(store->importNow(write("badversion.json", R"({"version":"x","modules":{}})")).result == ImportResult::Invalid);
    CHECK(store->importNow(write("empty.json", R"({"version":1,"modules":{}})")).result == ImportResult::NothingToImport);
    CHECK(store->importNow(write("nomodules.json", R"({"version":1})")).result == ImportResult::NothingToImport);
    CHECK(store->importNow(write("nothingvalid.json", R"({"modules":{"bad id":{},"token":{}}})")).result ==
          ImportResult::NothingToImport);
    CHECK(store->importNow(write("huge.json", std::string(config::kMaxConfigBytes + 1, ' '))).result == ImportResult::TooLarge);
    CHECK(store->importNow(dir / "missing.json").result == ImportResult::Unreadable);
    fs::create_directories(dir / "adir");
    CHECK(store->importNow(dir / "adir").result == ImportResult::Unreadable);
    CHECK(store->listPresets().empty());
    CHECK(readAll(dir / "future.json") == R"({"version":9,"modules":{"sliders":{"settings":{"count":5}}}})");

    // The store's own files are not an import source (an import must be a user-chosen copy).
    ModuleRegistry r;
    registerModules(r, {});
    GuiState gui;
    CHECK(store->writeNow(ConfigStore::snapshot(r, gui)));
    CHECK(store->importNow(t.root() / "config.json").result == ImportResult::Refused);
    CHECK(store->importNow(t.root() / "presets" / ".." / "config.json").result == ImportResult::Refused);
    CHECK(store->listPresets().empty());
}

TEST_CASE("import: a read-only source file is read, never modified") {
    TempDir t("i5");
    const fs::path copy = t.path() / "readonly-copy.json";
    writeAll(copy, kLegacyCopy);
    SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_READONLY);
    const Snapshot before = snap(copy);
    auto store = openStore(t.root());
    CHECK(store->importNow(copy).result == ImportResult::Imported);
    CHECK(same(before, snap(copy)));
    CHECK((GetFileAttributesW(copy.c_str()) & FILE_ATTRIBUTE_READONLY) != 0);
    SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL);  // let the temp directory be removed
}

TEST_CASE("import: asynchronous form reports through the callback") {
    TempDir t("i6");
    const fs::path copy = t.path() / "copy.json";
    writeAll(copy, kLegacyCopy);
    auto store = openStore(t.root());
    ImportOutcome got;
    bool called = false;
    store->importAsync(copy, [&](ImportOutcome o) {
        got = std::move(o);
        called = true;
    });
    CHECK(called && got.result == ImportResult::Imported);
}

MOTCHI_TEST_MAIN()
