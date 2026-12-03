// Q06: configuration round trip, absent/malformed/forward versions, corrupt backups, interrupted writes at store
// level, single-writer arbitration, future-schema protection and isolation from other data (MOD-02).
// Inline mode (no worker thread) keeps these deterministic; threads are covered by tests/integration/config.
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>

#include "motchi/config/config_store.h"
#include "../model/motchi_test.h"
#include "test_support.h"

using namespace motchi;
using namespace motchi::app;
using namespace motchi::test;
using motchi::config::IoCode;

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

std::unique_ptr<ConfigStore> openStore(const fs::path& root, std::shared_ptr<config::FileSystem> fsys = nullptr) {
    return std::make_unique<ConfigStore>(rootOf(root), nullptr, nullptr, std::move(fsys), fast());
}

std::string valid(int count) {
    return "{\"version\":1,\"modules\":{\"sliders\":{\"enabled\":true,\"settings\":{\"count\":" + std::to_string(count) +
           "}}}}";
}

int countOf(Reg& reg) { return static_cast<int>(reg.get<NumberSetting>("sliders", "count").value()); }

}  // namespace

TEST_CASE("store: first run creates the scoped layout, loads defaults and writes nothing") {
    TempDir t("s1");
    auto store = openStore(t.root());
    CHECK(store->writable() && store->status() == StoreStatus::Ok);
    CHECK(fs::is_directory(t.root()) && fs::is_directory(t.root() / "presets"));
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Missing);
    CHECK(!fileExists(t.root() / "config.json") && !fileExists(t.root() / "config.json.bak"));
    CHECK(fileNames(t.root()) == std::vector<std::string>{".motchi-config.lock"});  // the only file: the writer lock
    CHECK(countOf(reg) == 12);
    CHECK(!store->readOnly() && store->futureVersion() == 0);
}

TEST_CASE("store: schema v1 round trip is exact and keeps the previous file as the backup") {
    TempDir t("s2");
    auto store = openStore(t.root());
    Reg a;
    a.get<NumberSetting>("sliders", "count").set(33);
    a.get<ColorSetting>("showcase", "color").set(Color::rgb(0x123456, 77));
    a.get<TextSetting>("showcase", "label").set("h\xC3\xA9llo");
    a.r.find("placeholderA")->setEnabled(true);
    a.get<ChoiceSetting>("fpsDisplay", "position").set(2);
    a.get<NumberSetting>("clickgui", "scale").set(1.5);
    a.gui.columns[2] = {true, 120.5f, -40.0f, true};
    const json::Value snap = ConfigStore::snapshot(a.r, a.gui);
    CHECK(store->writeNow(snap));
    CHECK(!fileExists(t.root() / "config.json.bak"));
    CHECK(readAll(t.root() / "config.json") == json::write(snap));
    CHECK(snap.find("version")->asNumber() == 1);
    CHECK(snap.members()[0].key == "version" && snap.members()[1].key == "gui" && snap.members()[2].key == "modules");

    Reg b;
    CHECK(openStore(t.root())->load(b.r, b.gui) == LoadResult::Loaded);  // a second reader sees the same data
    CHECK(json::write(ConfigStore::snapshot(b.r, b.gui)) == json::write(snap));
    CHECK(b.gui.columns[2].custom && b.gui.columns[2].x == 120.5f && b.gui.columns[2].y == -40.0f &&
          b.gui.columns[2].collapsed);

    a.get<NumberSetting>("sliders", "count").set(34);
    CHECK(store->writeNow(ConfigStore::snapshot(a.r, a.gui)));
    CHECK(readAll(t.root() / "config.json.bak") == json::write(snap));  // previous version kept byte for byte
    CHECK(store->savesWritten() == 2);
    for (const auto& n : fileNames(t.root())) CHECK(!config::isTempFileName(n));
}

TEST_CASE("store: GUI column state is clamped and typed on load") {
    TempDir t("s3");
    writeAll(t.root() / "config.json",
             R"({"version":1,"gui":{"columns":{"combat":{"custom":true,"x":1e9,"y":-1e9,"collapsed":true},
                 "render":{"custom":"yes","x":"left","y":[1],"collapsed":1},"bogus":{"x":5},"world":5}}})");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Loaded);
    const ColumnState& c = reg.gui.columns[static_cast<size_t>(Category::Combat)];
    CHECK(c.custom && c.collapsed && c.x == 1e5f && c.y == -1e5f);
    const ColumnState& r = reg.gui.columns[static_cast<size_t>(Category::Render)];
    CHECK(!r.custom && !r.collapsed && r.x == 0 && r.y == 0);
    const ColumnState& w = reg.gui.columns[static_cast<size_t>(Category::World)];
    CHECK(!w.custom && w.x == 0);
}

TEST_CASE("versions: an absent version field means v1 (files written before the field existed)") {
    TempDir t("s4");
    writeAll(t.root() / "config.json", R"({"modules":{"sliders":{"enabled":true,"settings":{"count":9}}}})");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Loaded);
    CHECK(countOf(reg) == 9 && reg.r.find("sliders")->enabled());
    CHECK(!store->readOnly());
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));  // v1 files are migrated in place by a normal save
    CHECK(contains(readAll(t.root() / "config.json"), "\"version\": 1"));
    CHECK(readAll(t.root() / "config.json.bak") == R"({"modules":{"sliders":{"enabled":true,"settings":{"count":9}}}})");
}

TEST_CASE("versions: malformed documents are corrupt, kept aside and never applied") {
    const char* bad[] = {R"({"version":"one"})", R"({"version":0})", R"({"version":-1})", R"({"version":1.5})",
                         R"({"version":1000001})", R"({"version":null})", R"({"version":true})", R"({"version":[1]})",
                         R"({"version":1,"version":2})", "[1,2,3]", "\"text\"", "{", "", "not json", "null",
                         R"({"modules":[]})", R"({"modules":{},"gui":5})", R"({"version":1,)",
                         "{\"version\":1,\"modules\":{\"sliders\":{\"settings\":{\"count\":\xFF}}}}"};
    int n = 0;
    for (const char* text : bad) {
        TempDir t("s5-" + std::to_string(n++));
        const std::string body = text;
        writeAll(t.root() / "config.json", body);
        auto store = openStore(t.root());
        Reg reg;
        CHECK(store->load(reg.r, reg.gui) == LoadResult::Corrupt);
        CHECK(countOf(reg) == 12);  // defaults, nothing from the file
        CHECK(!fileExists(t.root() / "config.json") && readAll(t.root() / "config.json.broken") == body);
        CHECK(!store->readOnly());

        // With a valid backup the same corruption recovers instead.
        TempDir u("s5b-" + std::to_string(n));
        writeAll(u.root() / "config.json", body);
        writeAll(u.root() / "config.json.bak", valid(21));
        Reg again;
        CHECK(openStore(u.root())->load(again.r, again.gui) == LoadResult::RecoveredFromBackup);
        CHECK(countOf(again) == 21);
        CHECK(readAll(u.root() / "config.json.broken") == body);
    }
}

TEST_CASE("versions: oversized files are corrupt, not read into memory") {
    TempDir t("s6");
    writeAll(t.root() / "config.json", std::string(config::kMaxConfigBytes + 1, ' '));
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Corrupt);
    CHECK(fileExists(t.root() / "config.json.broken"));
    // A snapshot above the bound is refused instead of written.
    json::Value big = json::Value::object();
    big.set("version", 1);
    big.set("pad", std::string(config::kMaxConfigBytes, 'x'));
    CHECK(!store->writeNow(big) && store->status() == StoreStatus::TooLarge);
    CHECK(!fileExists(t.root() / "config.json"));
}

TEST_CASE("versions: a future schema loads read-only, is never rewritten, and migration keeps an exact copy") {
    TempDir t("s7");
    const std::string future =
        R"({"version":7,"futureField":{"a":1},"modules":{"sliders":{"enabled":true,"settings":{"count":40,"newThing":1}}},"gui":{"columns":{"world":{"custom":true,"x":5,"y":6,"collapsed":false}}}})";
    writeAll(t.root() / "config.json", future);
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::NewerVersion);
    CHECK(countOf(reg) == 40 && reg.r.find("sliders")->enabled());  // known fields are honoured
    CHECK(reg.gui.columns[static_cast<size_t>(Category::World)].custom);
    CHECK(store->readOnly() && store->futureVersion() == 7);

    reg.get<NumberSetting>("sliders", "count").set(2);
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(store->status() == StoreStatus::FutureSchema);
    CHECK(readAll(t.root() / "config.json") == future);  // byte-identical
    CHECK(!fileExists(t.root() / "config.json.bak") && !fileExists(t.root() / "config.json.v7.bak"));
    bool saidOk = true;
    store->saveAsync(ConfigStore::snapshot(reg.r, reg.gui), [&](bool ok) { saidOk = ok; });
    CHECK(!saidOk && readAll(t.root() / "config.json") == future);

    // Presets are a separate file set: they stay usable while config.json is protected.
    bool saved = false;
    store->savePresetAsync("Mine", reg.r, [&](bool ok) { saved = ok; });
    CHECK(saved && readAll(t.root() / "config.json") == future);

    bool migrated = false;
    store->migrateAsync([&](bool ok) { migrated = ok; });
    CHECK(migrated && !store->readOnly());
    CHECK(readAll(t.root() / "config.json.v7.bak") == future);  // exact original copy
    CHECK(readAll(t.root() / "config.json") == future);          // migration itself does not rewrite
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(contains(readAll(t.root() / "config.json"), "\"version\": 1") && !contains(readAll(t.root() / "config.json"), "futureField"));
    CHECK(readAll(t.root() / "config.json.v7.bak") == future);   // never touched again

    // Another future file with different content gets its own copy; an identical one reuses the existing copy.
    const std::string future2 = R"({"version":7,"other":true})";
    writeAll(t.root() / "config.json", future2);
    Reg r2;
    CHECK(store->load(r2.r, r2.gui) == LoadResult::NewerVersion && store->readOnly());
    bool m2 = false;
    store->migrateAsync([&](bool ok) { m2 = ok; });
    CHECK(m2 && readAll(t.root() / "config.json.v7.1.bak") == future2 && readAll(t.root() / "config.json.v7.bak") == future);
    writeAll(t.root() / "config.json", future2);
    CHECK(store->load(r2.r, r2.gui) == LoadResult::NewerVersion);
    bool m3 = false;
    store->migrateAsync([&](bool ok) { m3 = ok; });
    CHECK(m3 && !fileExists(t.root() / "config.json.v7.2.bak"));
    // Migration with nothing to migrate is a no-op success.
    bool m4 = false;
    store->migrateAsync([&](bool ok) { m4 = ok; });
    CHECK(m4);
}

TEST_CASE("versions: boundary values of the version field") {
    for (int v : {2, 3, 999, 1000000}) {
        TempDir t("s8-" + std::to_string(v));
        writeAll(t.root() / "config.json", "{\"version\":" + std::to_string(v) + ",\"modules\":{}}");
        auto store = openStore(t.root());
        Reg reg;
        CHECK(store->load(reg.r, reg.gui) == LoadResult::NewerVersion);
        CHECK(store->futureVersion() == v);
    }
    TempDir t("s8-one");
    writeAll(t.root() / "config.json", R"({"version":1.0,"modules":{}})");
    Reg reg;
    CHECK(openStore(t.root())->load(reg.r, reg.gui) == LoadResult::Loaded);  // 1.0 is the integer 1
}

TEST_CASE("versions: a future schema found only in the backup is protected too") {
    TempDir t("s9");
    const std::string future = R"({"version":3,"modules":{"sliders":{"settings":{"count":17}}}})";
    writeAll(t.root() / "config.json.bak", future);
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::NewerVersion);
    CHECK(countOf(reg) == 17 && store->readOnly());
    bool migrated = false;
    store->migrateAsync([&](bool ok) { migrated = ok; });
    CHECK(migrated && readAll(t.root() / "config.json.v3.bak") == future);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
}

TEST_CASE("versions: a newer build replacing config.json while we run is detected before we overwrite it") {
    TempDir t("s10");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    const std::string theirs = R"({"version":9,"theirs":true})";
    writeAll(t.root() / "config.json", theirs);
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(store->readOnly() && store->futureVersion() == 9 && store->status() == StoreStatus::FutureSchema);
    CHECK(readAll(t.root() / "config.json") == theirs);
}

TEST_CASE("backup: corrupt backup with a valid main is harmless and replaced by the next save") {
    TempDir t("s11");
    writeAll(t.root() / "config.json", valid(5));
    writeAll(t.root() / "config.json.bak", "garbage{{{");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Loaded && countOf(reg) == 5);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(readAll(t.root() / "config.json.bak") == valid(5));  // the valid previous main replaced the junk backup
}

TEST_CASE("backup: corrupt main and corrupt backup fall back to defaults without losing evidence") {
    TempDir t("s12");
    writeAll(t.root() / "config.json", "main-garbage");
    writeAll(t.root() / "config.json.bak", "backup-garbage");
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Corrupt);
    CHECK(countOf(reg) == 12);
    CHECK(readAll(t.root() / "config.json.broken") == "main-garbage");
    CHECK(readAll(t.root() / "config.json.bak") == "backup-garbage");
    reg.get<NumberSetting>("sliders", "count").set(7);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(readAll(t.root() / "config.json.bak") == "backup-garbage");  // main was missing: nothing rotated
    reg.get<NumberSetting>("sliders", "count").set(8);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    Reg back;
    CHECK(openStore(t.root())->load(back.r, back.gui) == LoadResult::Loaded && countOf(back) == 8);
    CHECK(contains(readAll(t.root() / "config.json.bak"), "\"count\": 7"));  // now a real previous version
}

TEST_CASE("backup: a main missing after an interrupted replace is recovered from the backup") {
    TempDir t("s13");
    writeAll(t.root() / "config.json.bak", valid(31));
    auto store = openStore(t.root());
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::RecoveredFromBackup && countOf(reg) == 31);
    CHECK(!store->readOnly());
    CHECK(!fileExists(t.root() / "config.json.broken"));  // missing is not broken
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(readAll(t.root() / "config.json.bak") == valid(31));  // the recovered backup stays
}

TEST_CASE("backup: a corrupt main never replaces the last good backup on the next save") {
    TempDir t("s14");
    auto store = openStore(t.root());
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(1);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    reg.get<NumberSetting>("sliders", "count").set(2);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    const std::string goodBackup = readAll(t.root() / "config.json.bak");
    CHECK(contains(goodBackup, "\"count\": 1"));
    writeAll(t.root() / "config.json", "{\"version\":1,\"modules\":{\"sli");  // torn by something else
    reg.get<NumberSetting>("sliders", "count").set(3);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(readAll(t.root() / "config.json.bak") == goodBackup);
    CHECK(readAll(t.root() / "config.json.broken") == "{\"version\":1,\"modules\":{\"sli");
    Reg back;
    CHECK(openStore(t.root())->load(back.r, back.gui) == LoadResult::Loaded && countOf(back) == 3);
}

TEST_CASE("interrupted writes at store level leave the previous configuration loadable") {
    TempDir t("s15");
    auto fault = std::make_shared<FaultFs>();
    auto store = openStore(t.root(), fault);
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(10);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    const std::string before = readAll(t.root() / "config.json");

    // Disk error on the replace: reported, nothing changed, nothing left behind, the next save works.
    fault->add({Op::Replace, 0, 1, IoCode::Other});
    reg.get<NumberSetting>("sliders", "count").set(11);
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)) && store->status() == StoreStatus::IoError);
    CHECK(readAll(t.root() / "config.json") == before);
    for (const auto& n : fileNames(t.root())) CHECK(!config::isTempFileName(n));
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)) && store->status() == StoreStatus::Ok);

    // Process crash mid-write: the half-written temp is an orphan; a restart removes it and loads the old file.
    reg.get<NumberSetting>("sliders", "count").set(12);
    const std::string old = readAll(t.root() / "config.json");
    auto crashing = std::make_shared<FaultFs>();
    crashing->add({Op::WriteNew, 0, 1, IoCode::Injected, Mode::TornWrite, "config.json"});
    {
        auto doomed = openStore(t.root(), crashing);
        CHECK(!doomed->writable());  // the first store still holds the writer lock: this models a stale view only
    }
    store.reset();  // simulate the previous process ending
    {
        auto doomed = openStore(t.root(), crashing);
        CHECK(doomed->writable());
        CHECK(!doomed->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
        CHECK(crashing->crashed());
    }
    size_t orphans = 0;
    for (const auto& n : fileNames(t.root())) orphans += config::isTempFileName(n) ? 1 : 0;
    CHECK(orphans == 1);
    CHECK(readAll(t.root() / "config.json") == old);

    auto restarted = openStore(t.root());  // restart
    orphans = 0;
    for (const auto& n : fileNames(t.root())) orphans += config::isTempFileName(n) ? 1 : 0;
    CHECK(orphans == 0);
    Reg after;
    CHECK(restarted->load(after.r, after.gui) == LoadResult::Loaded && countOf(after) == 11);
}

TEST_CASE("cancelled config reads never trigger backup recovery or replacement") {
    TempDir t("cancel-read");
    auto fault = std::make_shared<FaultFs>();
    auto store = openStore(t.root(), fault);
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(10);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    reg.get<NumberSetting>("sliders", "count").set(11);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    const std::string before = readAll(t.root() / "config.json");
    const std::string backup = readAll(t.root() / "config.json.bak");

    const int replacesBefore = fault->count("replace ");
    fault->add({Op::Read, 0, 1, IoCode::Cancelled, Mode::Fail, "config.json"});
    reg.get<NumberSetting>("sliders", "count").set(12);
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(store->status() == StoreStatus::IoError);
    CHECK(readAll(t.root() / "config.json") == before);
    CHECK(readAll(t.root() / "config.json.bak") == backup);
    CHECK(fault->count("replace ") == replacesBefore);

    fault->add({Op::WriteNew, 0, 1, IoCode::Cancelled, Mode::Fail, "config.json"});
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    CHECK(store->status() == StoreStatus::IoError);
    CHECK(readAll(t.root() / "config.json") == before);
    CHECK(readAll(t.root() / "config.json.bak") == backup);
    CHECK(fault->count("replace ") == replacesBefore);

    fault->add({Op::Read, 0, 1, IoCode::Cancelled, Mode::Fail, "config.json"});
    const int renamesBefore = fault->count("rename ");
    CHECK(store->read().result == LoadResult::Cancelled);
    CHECK(readAll(t.root() / "config.json") == before);
    CHECK(readAll(t.root() / "config.json.bak") == backup);
    CHECK(fault->count("rename ") == renamesBefore);
}

TEST_CASE("cancelled backup read preserves a corrupt primary without repair") {
    TempDir t("cancel-backup");
    const std::string broken = "{invalid json";
    const std::string backup = R"({"version":1,"modules":{}})";
    writeAll(t.root() / "config.json", broken);
    writeAll(t.root() / "config.json.bak", backup);
    auto fault = std::make_shared<FaultFs>();
    auto store = openStore(t.root(), fault);
    fault->add({Op::Read, 0, 1, IoCode::Cancelled, Mode::Fail, "config.json.bak"});
    const int renamesBefore = fault->count("rename ");
    CHECK(store->read().result == LoadResult::Cancelled);
    CHECK(readAll(t.root() / "config.json") == broken);
    CHECK(readAll(t.root() / "config.json.bak") == backup);
    CHECK(!fileExists(t.root() / "config.json.broken"));
    CHECK(fault->count("rename ") == renamesBefore);
}

TEST_CASE("cancelled migration comparison retains future-schema protection") {
    TempDir t("cancel-migrate");
    const std::string future = R"({"version":7,"future":true})";
    writeAll(t.root() / "config.json", future);
    writeAll(t.root() / "config.json.v7.bak", "preserve this existing copy");
    auto fault = std::make_shared<FaultFs>();
    auto store = openStore(t.root(), fault);
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::NewerVersion);
    fault->add({Op::Read, 0, 1, IoCode::Cancelled, Mode::Fail, "config.json.v7.bak"});
    const int copiesBefore = fault->count("copy ");
    bool migrated = true;
    store->migrateAsync([&](bool ok) { migrated = ok; });
    CHECK(!migrated && store->status() == StoreStatus::IoError);
    CHECK(store->readOnly() && store->futureVersion() == 7);
    CHECK(readAll(t.root() / "config.json") == future);
    CHECK(readAll(t.root() / "config.json.v7.bak") == "preserve this existing copy");
    CHECK(!fileExists(t.root() / "config.json.v7.1.bak"));
    CHECK(fault->count("copy ") == copiesBefore + 1);
}

TEST_CASE("interrupted writes: a replace that stops half way is rolled back at store level") {
    TempDir t("s16");
    auto fault = std::make_shared<FaultFs>();
    auto store = openStore(t.root(), fault);
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(4);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    reg.get<NumberSetting>("sliders", "count").set(5);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    fault->add({Op::Replace, 0, 1, IoCode::Injected, Mode::PartialReplace});
    reg.get<NumberSetting>("sliders", "count").set(6);
    CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    Reg back;
    CHECK(openStore(t.root())->load(back.r, back.gui) == LoadResult::Loaded && countOf(back) == 5);
}

TEST_CASE("arbitration: one writer per root; others read and are refused") {
    TempDir t("s17");
    auto first = openStore(t.root());
    CHECK(first->writable());
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(3);
    CHECK(first->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));

    auto second = openStore(t.root());
    CHECK(!second->writable() && second->status() == StoreStatus::WriterBusy);
    Reg other;
    CHECK(second->load(other.r, other.gui) == LoadResult::Loaded && countOf(other) == 3);  // reading is fine
    CHECK(!second->writeNow(ConfigStore::snapshot(other.r, other.gui)));
    CHECK(second->status() == StoreStatus::WriterBusy);
    bool ok = true;
    second->savePresetAsync("Nope", other.r, [&](bool r) { ok = r; });
    CHECK(!ok && !fileExists(t.root() / "presets" / "Nope.json"));
    CHECK(second->importNow(t.path() / "anything.json").result == ImportResult::Refused);

    // A damaged file is not moved aside by a store that is not the writer (it may be mid-write elsewhere).
    first.reset();
    auto writer = openStore(t.root());
    CHECK(writer->writable());
    writeAll(t.root() / "config.json", "{broken");
    auto reader = openStore(t.root());
    Reg r3;
    CHECK(reader->load(r3.r, r3.gui) != LoadResult::Loaded);
    CHECK(readAll(t.root() / "config.json") == "{broken" && !fileExists(t.root() / "config.json.broken"));
    writer.reset();
    reader.reset();
    CHECK(openStore(t.root())->writable());  // the lock is released with its owner
}

TEST_CASE("arbitration: an unusable root disables writes and reports it") {
    TempDir t("s18");
    {
        auto store = openStore(t.path() / "missing-parent" / "cfg");
        CHECK(!store->writable() && store->status() == StoreStatus::RootUnavailable);
        Reg reg;
        CHECK(store->load(reg.r, reg.gui) == LoadResult::Unavailable);
        CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
        CHECK(!fileExists(t.path() / "missing-parent"));  // never creates more than the last component
    }
    writeAll(t.path() / "afile", "x");
    {
        auto store = openStore(t.path() / "afile");  // a file where the root directory should be
        CHECK(!store->writable() && store->status() == StoreStatus::RootUnavailable);
        CHECK(readAll(t.path() / "afile") == "x");
    }
}

TEST_CASE("arbitration: a root or presets directory that is a junction or symlink is refused") {
    TempDir t("s18b");
    fs::create_directories(t.path() / "real" / "presets");
    const std::string cmd = "mklink /J \"" + (t.path() / "linkroot").string() + "\" \"" + (t.path() / "real").string() + "\" >nul 2>&1";
    if (std::system(("cmd /c " + cmd).c_str()) != 0 || !fs::exists(t.path() / "linkroot")) {
        std::printf("SKIPPED (a junction could not be created in this environment)\n");
        return;
    }
    {
        auto store = openStore(t.path() / "linkroot");
        CHECK(!store->writable() && store->status() == StoreStatus::RootUnavailable);
        Reg reg;
        CHECK(!store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
        CHECK(fileNames(t.path() / "real").empty());  // nothing was written through the link
    }
    fs::create_directories(t.root());
    const std::string cmd2 = "mklink /J \"" + (t.root() / "presets").string() + "\" \"" + (t.path() / "real" / "presets").string() + "\" >nul 2>&1";
    if (std::system(("cmd /c " + cmd2).c_str()) == 0) {
        auto store = openStore(t.root());
        CHECK(!store->writable() && store->status() == StoreStatus::RootUnavailable);
    }
    // Removing a junction (not its target) leaves the real directory alone.
    (void)std::system(("cmd /c rmdir \"" + (t.path() / "linkroot").string() + "\" >nul 2>&1").c_str());
    (void)std::system(("cmd /c rmdir \"" + (t.root() / "presets").string() + "\" >nul 2>&1").c_str());
}

TEST_CASE("isolation: only the store's own files are touched; credentials never enter the configuration") {
    TempDir t("s19");
    const fs::path root = t.root();
    writeAll(root / "trust-state.json", "{\"trusted\":true}");
    writeAll(root / "session.json", "{\"session\":\"abc\"}");
    writeAll(root / "preferences.ini", "startup=1");
    writeAll(root / "orphan.tmp12-3", "somebody else");
    writeAll(root / "presets" / "notes.txt", "mine");
    writeAll(root / "presets" / "bad name!.json", "{}");
    std::map<std::string, std::string> foreign;
    for (const auto& n : fileNames(root)) foreign[n] = readAll(root / n);
    for (const auto& n : fileNames(root / "presets")) foreign["presets/" + n] = readAll(root / "presets" / n);

    // A hostile or foreign config.json carrying credential-like and unknown members.
    writeAll(root / "config.json",
             R"({"version":1,"token":"T0K3N","serviceOrigin":"https://evil.example","credentials":{"user":"u"},
                 "modules":{"sliders":{"enabled":true,"token":"x","settings":{"count":8,"password":"p"}},
                            "password":{"enabled":true},"unknownModule":{"settings":{"a":1}}}})");
    auto store = openStore(root);
    Reg reg;
    CHECK(store->load(reg.r, reg.gui) == LoadResult::Loaded && countOf(reg) == 8);
    CHECK(store->writeNow(ConfigStore::snapshot(reg.r, reg.gui)));
    bool saved = false;
    store->savePresetAsync("Mine", reg.r, [&](bool ok) { saved = ok; });
    CHECK(saved);
    bool deleted = false;
    store->deletePresetAsync("Mine", [&](bool ok) { deleted = ok; });
    CHECK(deleted);

    const std::string written = readAll(root / "config.json");
    for (const char* leak : {"T0K3N", "evil.example", "credentials", "password", "token", "unknownModule", "serviceOrigin"})
        CHECK(!contains(written, leak));
    CHECK(!contains(readAll(root / "presets" / "Mine.json.bak"), "token"));
    for (const auto& [name, content] : foreign) {
        const fs::path p = name.rfind("presets/", 0) == 0 ? root / "presets" / name.substr(8) : root / name;
        CHECK(readAll(p) == content);  // byte-identical
    }
    CHECK(store->listPresets().empty());  // "bad name!.json" is not a valid preset name
    // The store's own file set is exactly the documented one.
    CHECK(fileNames(root) == (std::vector<std::string>{".motchi-config.lock", "config.json", "config.json.bak", "orphan.tmp12-3",
                                                        "preferences.ini",
                                                        "session.json", "trust-state.json"}));
}

TEST_CASE("snapshots are immutable values: later changes never alter what is written") {
    TempDir t("s20");
    auto store = openStore(t.root());
    Reg reg;
    reg.get<NumberSetting>("sliders", "count").set(1);
    json::Value snap = ConfigStore::snapshot(reg.r, reg.gui);
    reg.get<NumberSetting>("sliders", "count").set(2);
    reg.gui.columns[0].x = 99;
    CHECK(store->writeNow(snap));
    Reg back;
    CHECK(store->load(back.r, back.gui) == LoadResult::Loaded);
    CHECK(countOf(back) == 1 && back.gui.columns[0].x == 0);
    // No hidden global state: the snapshot of the changed registry differs.
    CHECK(json::write(ConfigStore::snapshot(reg.r, reg.gui)) != json::write(snap));
}

MOTCHI_TEST_MAIN()
