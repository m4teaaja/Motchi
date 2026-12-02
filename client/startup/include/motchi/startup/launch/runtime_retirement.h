// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <string_view>

#include "motchi/platform/win32.h"

namespace motchi::startup::launch {

// Deletes only the generated pair-id directory below the fixed QA runtime
// settings root. The runtime child must already have exited.
[[nodiscard]] bool retirePairedRuntimeSettings(std::wstring_view settingsRoot,
                                               std::wstring_view pairDirectory,
                                               uint64_t pairId) noexcept;

}  // namespace motchi::startup::launch
