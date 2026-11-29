// Provenance: reference A native/src/core/utf.cpp (SHA-256 0d8768860d83726264f255eb9948a509ce7efcb2d77e6818d6b7cd70b4b76800),
// adapted: toWide/fromWide unchanged; toWideStrict/fromWideStrict added.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/platform/utf16.h"

#include <climits>

#include "motchi/platform/win32.h"

namespace motchi::utf {

std::wstring toWide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string fromWide(std::wstring_view s) {
    if (s.empty()) return {};
    const int n =
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::optional<std::wstring> toWideStrict(std::string_view s, size_t maxBytes) {
    if (s.size() > maxBytes || s.size() > static_cast<size_t>(INT_MAX)) return std::nullopt;
    if (s.find('\0') != std::string_view::npos) return std::nullopt;
    if (s.empty()) return std::wstring{};
    const int len = static_cast<int>(s.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), len, nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), len, w.data(), n) != n) return std::nullopt;
    return w;
}

std::optional<std::string> fromWideStrict(std::wstring_view s, size_t maxUnits) {
    if (s.size() > maxUnits || s.size() > static_cast<size_t>(INT_MAX)) return std::nullopt;
    if (s.find(L'\0') != std::wstring_view::npos) return std::nullopt;
    if (s.empty()) return std::string{};
    const int len = static_cast<int>(s.size());
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::nullopt;
    std::string out(static_cast<size_t>(n), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), len, out.data(), n, nullptr, nullptr) != n)
        return std::nullopt;
    return out;
}

}  // namespace motchi::utf
