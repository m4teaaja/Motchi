// Native IDs for modules and settings. Independently authored for the product (A used unchecked strings).
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <cstddef>
#include <string_view>

namespace motchi::app {

// Stable native ID grammar for module IDs, setting IDs and group IDs:
//   [A-Za-z][A-Za-z0-9_]{0,47}
// IDs are persisted as JSON member names and form part of the configuration schema, so they never
// change once released. IDs that name credentials, trust state or a service origin are refused: the
// configuration store is never a place for them (ARCHITECTURE.md, Configuration).
inline constexpr size_t kMaxIdLength = 48;

[[nodiscard]] bool isValidId(std::string_view id) noexcept;

// The substrings (compared case-insensitively) that make an otherwise well-formed ID invalid.
[[nodiscard]] bool isReservedId(std::string_view id) noexcept;

}  // namespace motchi::app
