// Provenance: reference A native/src/app/config_store.cpp (SHA-256 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0),
// adapted: see config_store.h. Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/config/config_store.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace motchi::app {
namespace {

namespace fs = std::filesystem;
using config::FileStat;
using config::IoCode;
using config::IoStatus;

constexpr size_t kMaxPendingCallbacks = 64;
constexpr size_t kMaxListed = 1024;
constexpr int kMaxFutureCopies = 8;

bool isPresetModule(const Module& m) { return m.category() != Category::Client; }

void applyConfig(const json::Value& root, ModuleRegistry& registry, GuiState& gui) {
    if (const json::Value* modules = root.find("modules")) registry.load(*modules);
    const json::Value* g = root.find("gui");
    const json::Value* cols = g ? g->find("columns") : nullptr;
    if (!cols || !cols->isObject()) return;
    for (size_t i = 0; i < kCategoryCount; ++i) {
        const json::Value* c = cols->find(categoryId(static_cast<Category>(i)));
        if (!c || !c->isObject()) continue;
        ColumnState& s = gui.columns[i];
        auto num = [&](const char* key) {
            const json::Value* v = c->find(key);
            const double d = v ? v->asNumber(0.0) : 0.0;
            return std::isfinite(d) ? static_cast<float>(std::clamp(d, -1e5, 1e5)) : 0.0f;
        };
        s.custom = c->find("custom") && c->find("custom")->asBool();
        s.x = num("x");
        s.y = num("y");
        s.collapsed = c->find("collapsed") && c->find("collapsed")->asBool();
    }
}

json::Value presetSnapshot(const ModuleRegistry& registry) {
    json::Value root = json::Value::object();
    root.set("version", ConfigStore::kSchemaVersion);
    json::Value modules = json::Value::object();
    for (const auto& m : registry.modules())
        if (isPresetModule(*m)) modules.set(m->id(), m->save());
    root.set("modules", std::move(modules));
    return root;
}

uint64_t fnv1a64(std::string_view s) {
    uint64_t h = 1469598103934665603ull;
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

}  // namespace

struct ConfigStore::Impl {
    Impl(config::ScopedRoot r, std::shared_ptr<PersistenceWorker> w, std::shared_ptr<Mailbox> m,
         std::shared_ptr<config::FileSystem> f, config::AtomicWriteOptions o)
        : root(std::move(r)), fs(f ? std::move(f) : config::defaultFileSystem()), worker(std::move(w)),
          mailbox(std::move(m)), wopts(o) {}

    config::ScopedRoot root;
    std::shared_ptr<config::FileSystem> fs;
    std::shared_ptr<PersistenceWorker> worker;
    std::shared_ptr<Mailbox> mailbox;
    config::AtomicWriteOptions wopts;

    std::unique_ptr<config::FileLock> lock;
    bool rootOk = false;
    std::atomic<StoreStatus> status{StoreStatus::Ok};
    std::atomic<int> futureVersion{0};
    std::atomic<bool> futureFromBackup{false};
    std::atomic<bool> migrated{false};  // the future-schema file on disk was copied aside and may be replaced

    std::mutex ioMutex;  // every disk mutation: worker jobs, writeNow(), import, migrate
    uint64_t lastWrittenSeq = 0;  // guarded by ioMutex

    std::mutex pendingMutex;  // pending save, its callbacks and the sequence counter
    std::shared_ptr<const json::Value> pending;
    uint64_t pendingSeq = 0;
    std::vector<std::function<void(bool)>> pendingCallbacks;
    bool jobQueued = false;
    std::atomic<uint64_t> seqCounter{0};

    std::atomic<uint64_t> written{0}, coalesced{0};

    [[nodiscard]] bool writable() const { return rootOk && lock != nullptr; }

    bool checkWritable() {
        if (!rootOk) {
            status = StoreStatus::RootUnavailable;
            return false;
        }
        if (!lock) {
            status = StoreStatus::WriterBusy;
            return false;
        }
        return true;
    }

    void open() {
        const IoStatus r = fs->createDirectory(root.root());
        if (!r.ok()) {
            status = StoreStatus::RootUnavailable;
            return;
        }
        if (!fs->createDirectory(root.presetsDir()).ok()) {
            status = StoreStatus::RootUnavailable;
            return;
        }
        rootOk = true;
        const IoStatus l = fs->lock(root.lockFile(), lock);
        if (!l.ok()) {
            lock.reset();
            status = l.code == IoCode::SharingViolation || l.code == IoCode::AccessDenied ? StoreStatus::WriterBusy
                                                                                          : StoreStatus::IoError;
            return;
        }
        // We are the only writer: temporary files of a crashed writer are garbage. Only names this store
        // generates are touched.
        config::removeOrphanTemps(*fs, root.root(), [](std::string_view t) { return t == config::kConfigFile; });
        config::removeOrphanTemps(*fs, root.presetsDir(), [](std::string_view t) {
            return endsWith(t, config::kPresetExtension) &&
                   config::isValidPresetName(t.substr(0, t.size() - std::string_view(config::kPresetExtension).size()));
        });
    }

    // Reads one versioned file. Corrupt covers unreadable, oversized, not-a-file and invalid content.
    config::ParsedFile readParsed(const fs::path& path, bool* wasInvalidFile = nullptr, bool* wasCancelled = nullptr) {
        config::ParsedFile out;
        std::string text;
        const IoStatus r = fs->readFile(path, config::kMaxConfigBytes, text, false);
        if (!r.ok()) {
            if (r.code == IoCode::Cancelled && wasCancelled) *wasCancelled = true;
            out.status = r.code == IoCode::NotFound ? config::FileStatus::Missing : config::FileStatus::Corrupt;
            if (out.status == config::FileStatus::Corrupt) {
                out.error = r.code == IoCode::TooLarge ? "larger than 2 MiB" : "unreadable";
                if (wasInvalidFile && (r.code == IoCode::TooLarge)) *wasInvalidFile = true;
            }
            return out;
        }
        out = config::parseVersioned(text);
        if (out.status == config::FileStatus::Corrupt && wasInvalidFile) *wasInvalidFile = true;
        return out;
    }

    void setFuture(int version, bool fromBackup) {
        futureVersion.store(version, std::memory_order_release);
        futureFromBackup.store(fromBackup, std::memory_order_release);
        if (version > 0) migrated.store(false, std::memory_order_release);
    }

    LoadedConfig read() {
        LoadedConfig out;
        if (!rootOk) {
            out.result = LoadResult::Unavailable;
            return out;
        }
        bool moveAside = false;
        bool cancelled = false;
        config::ParsedFile main = readParsed(root.configFile(), &moveAside, &cancelled);
        if (cancelled) {
            out.result = LoadResult::Cancelled;
            return out;
        }
        bool fromBackup = false;
        if (main.status != config::FileStatus::Ok) {
            config::ParsedFile bak = readParsed(root.configBackup(), nullptr, &cancelled);
            if (cancelled) {
                out.result = LoadResult::Cancelled;
                return out;
            }
            if (main.status == config::FileStatus::Corrupt && moveAside && lock) {
                // Defer repair until the fallback read completed; cancellation must not mutate either file.
                std::lock_guard io(ioMutex);
                (void)fs->rename(root.configFile(), root.configBroken(), true);
            }
            if (bak.status == config::FileStatus::Ok) {
                main = std::move(bak);
                fromBackup = true;
            } else {
                out.result = main.status == config::FileStatus::Missing ? LoadResult::Missing : LoadResult::Corrupt;
                setFuture(0, false);
                return out;
            }
        }
        out.root = std::move(main.root);
        out.version = main.version;
        out.fromBackup = fromBackup;
        if (main.version > kSchemaVersion) {
            out.result = LoadResult::NewerVersion;
            setFuture(main.version, fromBackup);
        } else {
            out.result = fromBackup ? LoadResult::RecoveredFromBackup : LoadResult::Loaded;
            setFuture(0, false);
        }
        return out;
    }

    // Everything below runs with ioMutex held.
    bool writeConfigLocked(const json::Value& snap) {
        if (!checkWritable()) return false;
        if (futureVersion.load(std::memory_order_acquire) > 0) {
            status = StoreStatus::FutureSchema;
            return false;
        }
        const std::string data = json::write(snap);
        if (data.size() > config::kMaxConfigBytes) {
            status = StoreStatus::TooLarge;
            return false;
        }
        const fs::path target = root.configFile();
        const fs::path bak = root.configBackup();
        const fs::path* backupArg = nullptr;
        std::string current;
        const IoStatus rs = fs->readFile(target, config::kMaxConfigBytes, current, false);
        if (rs.code == IoCode::Cancelled) {
            status = StoreStatus::IoError;
            return false;  // cancellation is not evidence that the file is corrupt or safe to replace
        }
        if (rs.ok()) {
            const config::ParsedFile pf = config::parseVersioned(current);
            if (pf.status == config::FileStatus::Ok) {
                if (pf.version > kSchemaVersion) {
                    if (!migrated.load(std::memory_order_acquire)) {  // a newer build wrote it behind our back: protect it
                        setFuture(pf.version, false);
                        status = StoreStatus::FutureSchema;
                        return false;
                    }
                    // Migrated: an exact copy exists, so the future file is replaced and not rotated into the backup.
                } else {
                    backupArg = &bak;
                }
            } else {
                (void)fs->rename(target, root.configBroken(), true);  // an invalid file never replaces the good backup
            }
        } else if (rs.code == IoCode::TooLarge) {
            (void)fs->rename(target, root.configBroken(), true);
        } else if (rs.code != IoCode::NotFound) {
            backupArg = &bak;  // unreadable right now (scanner): the replace itself decides
        }
        const IoStatus w = config::writeFileAtomic(*fs, target, data, backupArg, wopts);
        status = w.ok() ? StoreStatus::Ok : StoreStatus::IoError;
        if (w.ok()) migrated.store(false, std::memory_order_release);
        return w.ok();
    }

    bool writeSnapshot(uint64_t seq, const json::Value& snap) {
        std::lock_guard io(ioMutex);
        if (seq < lastWrittenSeq) return true;  // a newer snapshot was already written: this one is superseded
        const bool ok = writeConfigLocked(snap);
        if (ok) {
            lastWrittenSeq = seq;
            written.fetch_add(1, std::memory_order_relaxed);
        }
        return ok;
    }

    // Runs `fn` on the owner thread through the mailbox (or inline without one). A closed mailbox drops it.
    void deliver(std::function<void()> fn) {
        if (mailbox) (void)mailbox->post(std::move(fn));
        else fn();
    }

    void runPendingSave() {
        std::shared_ptr<const json::Value> snap;
        uint64_t seq = 0;
        std::vector<std::function<void(bool)>> cbs;
        {
            std::lock_guard lk(pendingMutex);
            snap = std::move(pending);
            pending.reset();
            seq = pendingSeq;
            cbs = std::move(pendingCallbacks);
            pendingCallbacks.clear();
            jobQueued = false;
        }
        const bool ok = snap ? writeSnapshot(seq, *snap) : true;
        if (!cbs.empty()) {
            deliver([cbs = std::move(cbs), ok] {
                for (const auto& cb : cbs) cb(ok);
            });
        }
    }

    // Queue a job; when it cannot be queued (worker stopping, queue full) call `rejected` instead.
    void dispatch(std::function<void()> job, const std::function<void()>& rejected) {
        if (!worker) {
            job();
            return;
        }
        if (!worker->submit(std::move(job))) {
            status = StoreStatus::WorkerUnavailable;
            if (rejected) rejected();
        }
    }

    ImportOutcome importCopy(const fs::path& userCopy) {
        ImportOutcome out;
        if (!writable() || root.contains(userCopy)) {
            out.result = ImportResult::Refused;
            return out;
        }
        std::string text;
        // The user chose this file; follow a link they may have used to reach it. It is only ever read.
        const IoStatus rs = fs->readFile(userCopy, config::kMaxConfigBytes, text, true);
        if (!rs.ok()) {
            out.result = rs.code == IoCode::TooLarge ? ImportResult::TooLarge : ImportResult::Unreadable;
            return out;
        }
        const config::ParsedFile pf = config::parseVersioned(text);
        if (pf.status != config::FileStatus::Ok) {
            out.result = ImportResult::Invalid;
            return out;
        }
        if (pf.version > kSchemaVersion) {
            out.result = ImportResult::NewerVersion;  // a future-schema copy is left alone and not imported
            return out;
        }
        const json::Value* modules = pf.root.find("modules");
        if (!modules || modules->members().empty()) {
            out.result = ImportResult::NothingToImport;
            return out;
        }
        const json::Value cleaned = config::sanitizeModules(*modules, &out.dropped);
        if (cleaned.members().empty()) {
            out.result = ImportResult::NothingToImport;
            return out;
        }
        json::Value preset = json::Value::object();
        preset.set("version", kSchemaVersion);
        preset.set("modules", cleaned);
        const std::string data = json::write(preset);

        char name[40];
        std::snprintf(name, sizeof name, "Imported-%016llx",
                      static_cast<unsigned long long>(fnv1a64(json::write(cleaned, false))));
        out.presetName = name;
        const fs::path dest = root.presetFile(out.presetName);

        std::lock_guard io(ioMutex);
        std::string existing;
        const IoStatus es = fs->readFile(dest, config::kMaxConfigBytes, existing, false);
        if (es.code == IoCode::Cancelled) {
            status = StoreStatus::IoError;
            out.result = ImportResult::Unreadable;
            return out;  // cancellation is not proof that this destination is absent
        }
        if (es.ok()) {
            out.result = existing == data ? ImportResult::Duplicate : ImportResult::NameTaken;
            return out;
        }
        if (listPresetNames().size() >= config::kMaxPresets) {
            status = StoreStatus::TooManyPresets;
            out.result = ImportResult::Refused;
            return out;
        }
        const IoStatus w = config::writeFileAtomic(*fs, dest, data, nullptr, wopts);
        status = w.ok() ? StoreStatus::Ok : StoreStatus::IoError;
        out.result = w.ok() ? ImportResult::Imported : ImportResult::WriteFailed;
        return out;
    }

    // Keeps an untouched copy of the protected future-schema file, then lifts the protection.
    bool migrate() {
        const int version = futureVersion.load(std::memory_order_acquire);
        if (version == 0) return true;
        std::lock_guard io(ioMutex);
        if (!checkWritable()) return false;
        const fs::path source = futureFromBackup.load(std::memory_order_acquire) ? root.configBackup() : root.configFile();
        std::string original;
        if (!fs->readFile(source, config::kMaxConfigBytes, original, false).ok()) {
            status = StoreStatus::IoError;
            return false;
        }
        for (int k = 0; k < kMaxFutureCopies; ++k) {
            const fs::path dest = root.futureCopy(version, k);
            const IoStatus c = fs->copyNew(source, dest);
            if (!c.ok() && c.code != IoCode::AlreadyExists) {
                status = StoreStatus::IoError;
                return false;
            }
            if (!c.ok()) {  // a copy exists: reuse it when identical, otherwise try the next name
                std::string existing;
                const IoStatus rs = fs->readFile(dest, config::kMaxConfigBytes, existing, false);
                if (rs.code == IoCode::Cancelled) {
                    status = StoreStatus::IoError;
                    return false;
                }
                if (!rs.ok() || existing != original) continue;
            }
            futureVersion.store(0, std::memory_order_release);
            futureFromBackup.store(false, std::memory_order_release);
            migrated.store(true, std::memory_order_release);
            status = StoreStatus::Ok;
            return true;
        }
        status = StoreStatus::IoError;
        return false;
    }
    std::vector<std::string> listPresetNames() {
        std::vector<std::string> files;
        std::vector<std::string> out;
        if (!fs->listFiles(root.presetsDir(), kMaxListed, files).ok()) return out;
        const std::string_view ext = config::kPresetExtension;
        for (const std::string& f : files) {
            if (!endsWith(f, ext)) continue;
            std::string name = f.substr(0, f.size() - ext.size());
            if (config::isValidPresetName(name)) out.push_back(std::move(name));
        }
        std::sort(out.begin(), out.end());
        if (out.size() > config::kMaxPresets) out.resize(config::kMaxPresets);
        return out;
    }
};

ConfigStore::ConfigStore(config::ScopedRoot root, std::shared_ptr<PersistenceWorker> worker,
                         std::shared_ptr<Mailbox> mailbox, std::shared_ptr<config::FileSystem> fs,
                         config::AtomicWriteOptions writeOptions)
    : impl_(std::make_shared<Impl>(std::move(root), std::move(worker), std::move(mailbox), std::move(fs), writeOptions)) {
    impl_->open();
}

ConfigStore::~ConfigStore() = default;

const config::ScopedRoot& ConfigStore::root() const { return impl_->root; }
bool ConfigStore::writable() const { return impl_->writable(); }
StoreStatus ConfigStore::status() const { return impl_->status.load(std::memory_order_acquire); }
bool ConfigStore::readOnly() const { return impl_->futureVersion.load(std::memory_order_acquire) > 0; }
int ConfigStore::futureVersion() const { return impl_->futureVersion.load(std::memory_order_acquire); }
uint64_t ConfigStore::savesWritten() const { return impl_->written.load(std::memory_order_relaxed); }
uint64_t ConfigStore::savesCoalesced() const { return impl_->coalesced.load(std::memory_order_relaxed); }

// ---------------------------------------------------------------- load

LoadedConfig ConfigStore::read() const { return impl_->read(); }

LoadResult ConfigStore::apply(const LoadedConfig& loaded, ModuleRegistry& registry, GuiState& gui) const {
    switch (loaded.result) {
        case LoadResult::Loaded:
        case LoadResult::RecoveredFromBackup:
        case LoadResult::NewerVersion:
            // A future-schema file: known fields load, the protection set by read() stays in force.
            applyConfig(loaded.root, registry, gui);
            if (loaded.result == LoadResult::NewerVersion)
                impl_->setFuture(loaded.version, loaded.fromBackup);
            break;
        default: break;
    }
    return loaded.result;
}

void ConfigStore::readAsync(std::function<void(LoadedConfig)> onDone) const {
    if (!onDone) return;
    auto impl = impl_;
    impl->dispatch(
        [impl, onDone] {
            auto loaded = std::make_shared<LoadedConfig>(impl->read());
            impl->deliver([onDone, loaded] { onDone(std::move(*loaded)); });
        },
        [onDone] {
            LoadedConfig none;
            none.result = LoadResult::Unavailable;
            onDone(std::move(none));
        });
}

// ---------------------------------------------------------------- save

json::Value ConfigStore::snapshot(const ModuleRegistry& registry, const GuiState& gui) {
    json::Value root = json::Value::object();
    root.set("version", kSchemaVersion);
    json::Value cols = json::Value::object();
    for (size_t i = 0; i < kCategoryCount; ++i) {
        const ColumnState& s = gui.columns[i];
        json::Value c = json::Value::object();
        c.set("custom", s.custom);
        c.set("x", static_cast<double>(s.x));
        c.set("y", static_cast<double>(s.y));
        c.set("collapsed", s.collapsed);
        cols.set(categoryId(static_cast<Category>(i)), std::move(c));
    }
    json::Value g = json::Value::object();
    g.set("columns", std::move(cols));
    root.set("gui", std::move(g));
    root.set("modules", registry.save());
    return root;
}

bool ConfigStore::writeNow(const json::Value& snap) const {
    const uint64_t seq = impl_->seqCounter.fetch_add(1, std::memory_order_acq_rel) + 1;
    return impl_->writeSnapshot(seq, snap);
}

void ConfigStore::saveAsync(json::Value snap, std::function<void(bool)> onDone) const {
    auto impl = impl_;
    auto data = std::make_shared<const json::Value>(std::move(snap));
    bool needJob = false;
    {
        std::lock_guard lk(impl->pendingMutex);
        if (impl->pending) impl->coalesced.fetch_add(1, std::memory_order_relaxed);
        impl->pending = std::move(data);
        impl->pendingSeq = impl->seqCounter.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (onDone) {
            // Bounded: behind one stuck write only the newest waiters are kept. They all learn the result of the same write,
            // so the discarded older callbacks would have heard nothing different.
            if (impl->pendingCallbacks.size() >= kMaxPendingCallbacks) impl->pendingCallbacks.erase(impl->pendingCallbacks.begin());
            impl->pendingCallbacks.push_back(std::move(onDone));
        }
        needJob = !impl->jobQueued;
        if (needJob) impl->jobQueued = true;
    }
    if (!needJob) return;
    impl->dispatch([impl] { impl->runPendingSave(); }, [impl] {
        // Could not queue: report failure to the waiters. The newest snapshot stays pending and is written by
        // the next job that does get queued, or by writeNow() at shutdown.
        std::vector<std::function<void(bool)>> cbs;
        {
            std::lock_guard lk(impl->pendingMutex);
            cbs = std::move(impl->pendingCallbacks);
            impl->pendingCallbacks.clear();
            impl->jobQueued = false;
        }
        if (!cbs.empty()) {
            impl->deliver([cbs = std::move(cbs)] {
                for (const auto& cb : cbs) cb(false);
            });
        }
    });
}

// ---------------------------------------------------------------- presets

std::vector<std::string> ConfigStore::listPresets() const { return impl_->listPresetNames(); }

void ConfigStore::listPresetsAsync(std::function<void(std::vector<std::string>)> onDone) const {
    if (!onDone) return;
    auto impl = impl_;
    impl->dispatch(
        [impl, onDone] {
            auto list = std::make_shared<std::vector<std::string>>(impl->listPresetNames());
            impl->deliver([onDone, list] { onDone(std::move(*list)); });
        },
        [onDone] { onDone({}); });
}

void ConfigStore::savePresetAsync(std::string name, const ModuleRegistry& registry,
                                  std::function<void(bool)> onDone) const {
    auto impl = impl_;
    if (!config::isValidPresetName(name)) {
        impl->status = StoreStatus::InvalidName;
        if (onDone) onDone(false);
        return;
    }
    auto data = std::make_shared<const json::Value>(presetSnapshot(registry));  // snapshot now, on the owner thread
    impl->dispatch(
        [impl, name = std::move(name), data, onDone] {
            bool ok = false;
            {
                std::lock_guard io(impl->ioMutex);
                if (impl->checkWritable()) {
                    const std::string text = json::write(*data);
                    const fs::path path = impl->root.presetFile(name);
                    const fs::path bak = impl->root.presetBackup(name);
                    FileStat st;
                    const bool exists = impl->fs->stat(path, st).ok() && st.exists;
                    if (text.size() > config::kMaxConfigBytes) {
                        impl->status = StoreStatus::TooLarge;
                    } else if (!exists && impl->listPresetNames().size() >= config::kMaxPresets) {
                        impl->status = StoreStatus::TooManyPresets;
                    } else {
                        ok = config::writeFileAtomic(*impl->fs, path, text, exists ? &bak : nullptr, impl->wopts).ok();
                        impl->status = ok ? StoreStatus::Ok : StoreStatus::IoError;
                    }
                }
            }
            if (onDone) impl->deliver([onDone, ok] { onDone(ok); });
        },
        [onDone] {
            if (onDone) onDone(false);
        });
}

void ConfigStore::loadPresetAsync(std::string name, std::function<void(std::optional<json::Value>)> onDone) const {
    if (!onDone) return;
    auto impl = impl_;
    if (!config::isValidPresetName(name)) {
        impl->status = StoreStatus::InvalidName;
        onDone(std::nullopt);
        return;
    }
    impl->dispatch(
        [impl, name = std::move(name), onDone] {
            auto modules = std::make_shared<std::optional<json::Value>>();
            const config::ParsedFile f = impl->readParsed(impl->root.presetFile(name));
            // A future-schema or damaged preset is reported as absent and its file is left exactly as found.
            if (f.status == config::FileStatus::Ok && f.version <= kSchemaVersion) {
                if (const json::Value* m = f.root.find("modules")) *modules = config::sanitizeModules(*m);
            }
            impl->deliver([onDone, modules] { onDone(std::move(*modules)); });
        },
        [onDone] { onDone(std::nullopt); });
}

size_t ConfigStore::applyPreset(const json::Value& modules, ModuleRegistry& registry) {
    size_t applied = 0;
    registry.beginBatch();
    for (const auto& m : registry.modules()) {
        if (!isPresetModule(*m)) continue;
        if (const json::Value* mv = modules.find(m->id())) {
            m->load(*mv);
            ++applied;
        }
    }
    registry.endBatch();
    return applied;
}

void ConfigStore::deletePresetAsync(std::string name, std::function<void(bool)> onDone) const {
    auto impl = impl_;
    if (!config::isValidPresetName(name)) {
        impl->status = StoreStatus::InvalidName;
        if (onDone) onDone(false);
        return;
    }
    impl->dispatch(
        [impl, name = std::move(name), onDone] {
            bool ok = false;
            {
                std::lock_guard io(impl->ioMutex);
                if (impl->checkWritable()) {
                    // Recoverable: the file becomes <name>.json.bak and leaves the list.
                    const IoStatus r =
                        impl->fs->rename(impl->root.presetFile(name), impl->root.presetBackup(name), true);
                    ok = r.ok();
                    impl->status = ok ? StoreStatus::Ok : (r.code == IoCode::NotFound ? StoreStatus::NotFound
                                                                                      : StoreStatus::IoError);
                }
            }
            if (onDone) impl->deliver([onDone, ok] { onDone(ok); });
        },
        [onDone] {
            if (onDone) onDone(false);
        });
}

// ---------------------------------------------------------------- import and migration

ImportOutcome ConfigStore::importNow(const fs::path& userCopy) const { return impl_->importCopy(userCopy); }

void ConfigStore::importAsync(fs::path userCopy, std::function<void(ImportOutcome)> onDone) const {
    if (!onDone) return;
    auto impl = impl_;
    impl->dispatch(
        [impl, userCopy = std::move(userCopy), onDone] {
            auto outcome = std::make_shared<ImportOutcome>(impl->importCopy(userCopy));
            impl->deliver([onDone, outcome] { onDone(std::move(*outcome)); });
        },
        [onDone] { onDone(ImportOutcome{}); });
}

void ConfigStore::migrateAsync(std::function<void(bool)> onDone) const {
    auto impl = impl_;
    impl->dispatch(
        [impl, onDone] {
            const bool ok = impl->migrate();
            if (onDone) impl->deliver([onDone, ok] { onDone(ok); });
        },
        [onDone] {
            if (onDone) onDone(false);
        });
}

}  // namespace motchi::app
