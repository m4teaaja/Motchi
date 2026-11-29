// Provenance: reference A native/src/core/utf.h (SHA-256 67778e287edf2b4c176620050964c6acbab585e858d7f1d3991ee3bdccdadefa),
// adapted: toWide/fromWide kept; strict, size-bounded variants added.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace motchi::utf {

// Lossy conversions (reference A behavior): invalid input is replaced with U+FFFD. For display text only.
std::wstring toWide(std::string_view s);
std::string fromWide(std::wstring_view s);

// Strict conversions: return nullopt on invalid input, embedded NUL or input above maxBytes/maxUnits.
// Use for paths, identifiers and anything that crosses a contract boundary.
std::optional<std::wstring> toWideStrict(std::string_view s, size_t maxBytes);
std::optional<std::string> fromWideStrict(std::wstring_view s, size_t maxUnits);

}  // namespace motchi::utf
