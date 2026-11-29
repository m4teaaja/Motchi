// Provenance: reference A native/src/core/utf.cpp (SHA-256 0d8768860d83726264f255eb9948a509ce7efcb2d77e6818d6b7cd70b4b76800),
// adapted: next/prevBoundary/nextBoundary/codepointCount/isValidScalar/appendUtf8 unchanged; isValid added;
// toWide/fromWide moved to client/platform/windows/src/utf16.cpp.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/core/utf8.h"

namespace motchi::utf {

uint32_t next(std::string_view s, size_t& i) noexcept {
    if (i >= s.size()) return 0;
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        ++i;
        return b0;
    }
    int len = 0;
    uint32_t cp = 0;
    if ((b0 & 0xE0) == 0xC0) {
        len = 2;
        cp = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3;
        cp = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        len = 4;
        cp = b0 & 0x07;
    } else {
        ++i;
        return kReplacement;
    }
    if (i + static_cast<size_t>(len) > s.size()) {
        i = s.size();
        return kReplacement;
    }
    for (int k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
        if ((b & 0xC0) != 0x80) {
            i += static_cast<size_t>(k);
            return kReplacement;
        }
        cp = (cp << 6) | (b & 0x3F);
    }
    i += static_cast<size_t>(len);
    static constexpr uint32_t kMin[] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < kMin[len] || !isValidScalar(cp)) return kReplacement;
    return cp;
}

size_t prevBoundary(std::string_view s, size_t i) noexcept {
    if (i == 0 || s.empty()) return 0;
    if (i > s.size()) i = s.size();
    size_t j = i - 1;
    while (j > 0 && (static_cast<unsigned char>(s[j]) & 0xC0) == 0x80) --j;
    return j;
}

size_t nextBoundary(std::string_view s, size_t i) noexcept {
    if (i >= s.size()) return s.size();
    next(s, i);
    return i;
}

size_t codepointCount(std::string_view s) noexcept {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        next(s, i);
        ++n;
    }
    return n;
}

bool isValidScalar(uint32_t cp) noexcept { return cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF); }

void appendUtf8(std::string& out, uint32_t cp) {
    if (!isValidScalar(cp)) cp = kReplacement;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool isValid(std::string_view s, bool allowNul) noexcept {
    size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80) {
            if (b0 == 0 && !allowNul) return false;
            ++i;
            continue;
        }
        size_t need = 0;
        uint32_t cp = 0;
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            need = 1;
            cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            need = 2;
            cp = b0 & 0x0Fu;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            need = 3;
            cp = b0 & 0x07u;
        } else {
            return false;
        }
        if (s.size() - i <= need) return false;
        for (size_t k = 1; k <= need; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if ((need == 2 && cp < 0x800) || (need == 3 && (cp < 0x10000 || cp > 0x10FFFF))) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += need + 1;
    }
    return true;
}

}  // namespace motchi::utf
