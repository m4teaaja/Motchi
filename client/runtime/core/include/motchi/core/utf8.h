// Provenance: reference A native/src/core/utf.h (SHA-256 67778e287edf2b4c176620050964c6acbab585e858d7f1d3991ee3bdccdadefa),
// adapted: portable code-point functions unchanged, strict validation added, UTF-16 conversion moved to
// client/platform/windows (motchi/platform/utf16.h).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace motchi::utf {

constexpr uint32_t kReplacement = 0xFFFD;

// Decodes one code point starting at `i` and advances `i`. Invalid sequences yield U+FFFD.
uint32_t next(std::string_view s, size_t& i) noexcept;
// Byte index of the code point boundary before `i` (0 if none).
size_t prevBoundary(std::string_view s, size_t i) noexcept;
// Byte index of the code point boundary after `i` (s.size() if none).
size_t nextBoundary(std::string_view s, size_t i) noexcept;
size_t codepointCount(std::string_view s) noexcept;

void appendUtf8(std::string& out, uint32_t cp);
[[nodiscard]] bool isValidScalar(uint32_t cp) noexcept;

// Strict RFC 3629 validation: no overlong forms, surrogates, values above U+10FFFF or truncated sequences.
// U+0000 is rejected unless allowNul is set. Use this, not next(), for any data that crosses a trust or
// contract boundary (Runtime V1 spans, paths, configuration keys).
[[nodiscard]] bool isValid(std::string_view s, bool allowNul = false) noexcept;

}  // namespace motchi::utf
