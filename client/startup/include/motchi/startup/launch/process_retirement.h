// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

namespace motchi::startup::launch::detail {

// Keep process custody until the owner has observed the process signaled.
template<class Wait, class Release>
bool waitThenRelease(Wait&& wait, Release&& release) noexcept {
    if (!wait()) return false;
    release();
    return true;
}

}  // namespace motchi::startup::launch::detail
