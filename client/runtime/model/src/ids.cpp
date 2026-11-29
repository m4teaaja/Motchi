// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/model/ids.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace motchi::app {
namespace {

char lowerAscii(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

constexpr std::array<std::string_view, 9> kReserved{
    "password", "passwd", "token", "secret", "credential", "apikey", "signingkey", "serviceorigin", "trust"};

}  // namespace

bool isReservedId(std::string_view id) noexcept {
    for (const std::string_view word : kReserved) {
        if (id.size() < word.size()) continue;
        for (size_t i = 0; i + word.size() <= id.size(); ++i) {
            bool match = true;
            for (size_t j = 0; j < word.size(); ++j) {
                if (lowerAscii(id[i + j]) != word[j]) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
    }
    return false;
}

bool isValidId(std::string_view id) noexcept {
    if (id.empty() || id.size() > kMaxIdLength) return false;
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (!alpha(id.front())) return false;
    if (!std::all_of(id.begin(), id.end(), [&](char c) { return alpha(c) || digit(c) || c == '_'; })) return false;
    return !isReservedId(id);
}

}  // namespace motchi::app
