// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <optional>

#include "motchi/config/config_store.h"

namespace motchi::host {

// The UI retains its latest change until the store confirms it. After the
// render callback and persistence jobs drain, the shutdown owner may flush.
class SettingsCheckpoint {
public:
    void submit(app::ConfigStore& store, json::Value snapshot);
    [[nodiscard]] bool pending() const noexcept { return snapshot_.has_value(); }
    bool flush(app::ConfigStore& store);

private:
    std::optional<json::Value> snapshot_;
    uint64_t revision_ = 0;
};

}  // namespace motchi::host
