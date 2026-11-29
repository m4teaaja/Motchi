// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/settings_checkpoint.h"

namespace motchi::host {

void SettingsCheckpoint::submit(app::ConfigStore& store, json::Value snapshot) {
    snapshot_.emplace(std::move(snapshot));
    const uint64_t revision = ++revision_;
    store.saveAsync(*snapshot_, [this, revision](bool saved) {
        if (saved && revision == revision_) snapshot_.reset();
    });
}

bool SettingsCheckpoint::flush(app::ConfigStore& store) {
    if (!snapshot_) return true;
    // A successful completion may have been queued after the UI stopped.
    // Avoid rotating the same bytes into the backup in that case.
    std::string written;
    const bool current = config::defaultFileSystem()->readFile(
        store.root().configFile(), config::kMaxConfigBytes, written, false).ok() &&
        written == json::write(*snapshot_);
    if (!current && !store.writeNow(*snapshot_)) return false;
    snapshot_.reset();
    return true;
}

}  // namespace motchi::host
