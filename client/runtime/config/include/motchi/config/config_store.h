// Provenance: reference A native/src/app/config_store.h (SHA-256 a330005b98f65df1a1e295934b650bfe9a7e58cbd91991dee9a5c553aa517f6a),
// adapted: scoped trusted root and injectable file system instead of a bare directory string; single-writer
// lock; future-schema read-only mode with explicit migration; coalescing at store level so every superseded
// save still receives a result; validated import of a user-chosen copy; preset delete keeps a .bak. A's
// class names, LoadResult values and the async preset shape are kept so the preset widget binds unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "motchi/config/atomic_write.h"
#include "motchi/config/file_system.h"
#include "motchi/config/persistence.h"
#include "motchi/config/schema.h"
#include "motchi/config/scoped_root.h"
#include "motchi/model/gui_state.h"
#include "motchi/model/module_registry.h"

namespace motchi::app {

// What load() found on disk.
enum class LoadResult {
    Loaded,               // config.json was valid
    RecoveredFromBackup,  // config.json was missing or corrupt; config.json.bak was used (a broken file is kept)
    NewerVersion,         // written by a newer build: known fields loaded, the file is now READ-ONLY (see migrate)
    Missing,              // nothing saved yet
    Corrupt,              // unreadable and no usable backup: defaults (a broken file is kept)
    Unavailable,          // the root could not be opened (not a private directory, I/O error): defaults, no writes
    Cancelled,            // a config read was cancelled; no config was applied or repaired and no write was attempted
};

// Why the store refuses or failed to write. Valid for the most recent operation that wrote or tried to.
enum class StoreStatus : uint8_t {
    Ok,
    RootUnavailable,    // directory missing/unsafe and could not be created
    WriterBusy,         // another process or store instance holds the writer lock: this one reads only
    FutureSchema,       // config.json has a newer schema: protected until migrate
    InvalidName,        // preset name rejected
    TooLarge,           // snapshot or preset above the size bound
    TooManyPresets,
    NotFound,
    IoError,            // disk error after bounded retries; the previous files are intact
    WorkerUnavailable,  // the persistence worker is stopping or its queue is full
};

// What load() read, separated from applying it so the disk read can run off the owner thread.
struct LoadedConfig {
    LoadResult result = LoadResult::Missing;
    json::Value root;       // the parsed config.json (or backup) when result is Loaded/RecoveredFromBackup/NewerVersion
    int version = 0;
    bool fromBackup = false;
};

enum class ImportResult : uint8_t {
    Imported,      // a new preset was written
    Duplicate,     // an identical preset already exists (nothing written)
    NothingToImport,
    NewerVersion,  // the copy has a future schema: left alone, nothing imported
    Invalid,       // not a Motchi configuration (parse/structure)
    TooLarge,
    Unreadable,
    Refused,       // store not writable, or the path is inside the store's own root
    NameTaken,     // hash collision with different content (practically impossible)
    WriteFailed,   // the preset could not be written; nothing changed
};

struct ImportOutcome {
    ImportResult result = ImportResult::Refused;
    std::string presetName;  // Imported or Duplicate: the preset that holds the data
    size_t dropped = 0;      // members discarded by sanitising (unknown IDs, credential-like names)
};

// Persists module settings, GUI layout and presets as JSON under a trusted scoped root.
//
// * The owner thread only builds immutable snapshots (json::Value); serialisation, writing, flushing and
//   renaming run on the PersistenceWorker. Snapshots coalesce: rapid changes produce one write of the newest
//   state, and every caller's completion callback gets the result of the write that covers its snapshot.
// * Writes are atomic (exclusive temp file, flush, replace) and keep the previous valid file as config.json.bak.
//   A config.json that fails validation is never rotated into the backup.
// * Loading validates the schema version and falls back to the backup when the file is corrupt or missing.
// * A future-schema config.json is loaded for its known fields and then protected: writes to it are refused
//   (StoreStatus::FutureSchema) until the user migrates, which first keeps an untouched copy.
// * One writer per root (advisory lock). A second store on the same root can read, not write.
// * Importing reads a user-chosen COPY, never modifies it, and writes only a new preset.
// * Results come back through the mailbox and run on the owner thread; a closed mailbox drops late results.
//
// Thread affinity: construct, load(), apply and the *Async calls on the owner thread. The worker only runs
// closures that capture shared immutable state. `worker`/`mailbox` may be null (tests, or no thread
// available): operations then run inline and results are delivered inline.
class ConfigStore {
public:
    static constexpr int kSchemaVersion = config::kSchemaVersion;

    ConfigStore(config::ScopedRoot root, std::shared_ptr<PersistenceWorker> worker = nullptr,
                std::shared_ptr<Mailbox> mailbox = nullptr, std::shared_ptr<config::FileSystem> fs = nullptr,
                config::AtomicWriteOptions writeOptions = {});
    ~ConfigStore();
    ConfigStore(const ConfigStore&) = delete;
    ConfigStore& operator=(const ConfigStore&) = delete;

    // ---- load ---------------------------------------------------------------------------------------------
    [[nodiscard]] LoadedConfig read() const;  // disk only: safe on the worker or inline
    // Applies what read() found and updates the future-schema protection. Owner thread.
    LoadResult apply(const LoadedConfig& loaded, ModuleRegistry& registry, GuiState& gui) const;
    LoadResult load(ModuleRegistry& registry, GuiState& gui) const { return apply(read(), registry, gui); }
    // read() on the worker; `onDone` runs on the owner thread via the mailbox.
    void readAsync(std::function<void(LoadedConfig)> onDone) const;

    // ---- save ---------------------------------------------------------------------------------------------
    // Immutable snapshot of everything config.json contains.
    [[nodiscard]] static json::Value snapshot(const ModuleRegistry& registry, const GuiState& gui);
    // Queues the snapshot for writing (latest wins). `onDone(ok)` runs on the owner thread with the result of the write
    // that covers this snapshot (the newest pending one, or the same write if this was superseded). At most 64
    // callbacks wait behind one write; older ones are discarded. After the worker stops it reports false.
    void saveAsync(json::Value snapshot, std::function<void(bool)> onDone = nullptr) const;
    // Synchronous write on the calling thread (tests and shutdown flush).
    [[nodiscard]] bool writeNow(const json::Value& snapshot) const;

    // ---- presets ------------------------------------------------------------------------------------------
    void listPresetsAsync(std::function<void(std::vector<std::string>)> onDone) const;
    void savePresetAsync(std::string name, const ModuleRegistry& registry, std::function<void(bool)> onDone) const;
    // Reads and validates the preset on the worker; onDone receives its modules object, empty for a missing,
    // corrupt, oversized or future-schema preset (those files are never modified).
    void loadPresetAsync(std::string name, std::function<void(std::optional<json::Value>)> onDone) const;
    // Moves the preset to <name>.json.bak (recoverable); it disappears from the list.
    void deletePresetAsync(std::string name, std::function<void(bool)> onDone) const;
    // Applies a preset's modules object (owner thread; one batched change notification). Client-category modules
    // are not part of presets. Returns the number of modules the preset carried data for.
    static size_t applyPreset(const json::Value& modules, ModuleRegistry& registry);

    [[nodiscard]] std::vector<std::string> listPresets() const;
    [[nodiscard]] static bool isValidPresetName(std::string_view name) { return config::isValidPresetName(name); }

    // ---- import (user-opted copies only) ------------------------------------------------------------------
    // Reads `userCopy` (a file the user chose and is a COPY of an earlier Motchi config or preset; the original
    // is never opened for writing), validates and sanitises it, and writes it as the preset "Imported-<hash>".
    // The live configuration is not touched. Blocking: call on the worker or from tooling.
    [[nodiscard]] ImportOutcome importNow(const std::filesystem::path& userCopy) const;
    void importAsync(std::filesystem::path userCopy, std::function<void(ImportOutcome)> onDone) const;

    // ---- future-schema protection -------------------------------------------------------------------------
    [[nodiscard]] bool readOnly() const;        // config.json is a future schema and protected
    [[nodiscard]] int futureVersion() const;    // its version, 0 when not protected
    // Keeps an untouched copy of the future-schema file as config.json.v<N>[.k].bak, then lifts the protection
    // so the next save writes the current schema. `onDone(false)` when the copy could not be made (protection
    // stays). Explicit user action only.
    void migrateAsync(std::function<void(bool)> onDone) const;

    // ---- state --------------------------------------------------------------------------------------------
    [[nodiscard]] bool writable() const;        // writer lock held and root usable
    [[nodiscard]] StoreStatus status() const;   // most recent write/open outcome
    [[nodiscard]] const config::ScopedRoot& root() const;
    [[nodiscard]] uint64_t savesWritten() const;     // atomic config.json writes performed
    [[nodiscard]] uint64_t savesCoalesced() const;   // snapshots replaced by a newer one before being written

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace motchi::app
