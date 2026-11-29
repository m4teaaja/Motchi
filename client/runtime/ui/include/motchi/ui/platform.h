#pragma once
#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

#include "motchi/core/utf8.h"

namespace motchi::ui {

// Owned by the composition. Calls are confined to the UI/render thread.
// Implementations are non-reentrant and must never call back into the UI.
class Clipboard {
public:
    static constexpr size_t kMaxBytes = 4096 * 4;
    virtual ~Clipboard() = default;

    // Returns a view of the caller's buffer. Unavailable, oversize or invalid UTF-8
    // reads return empty. Implementations must bound native reads and conversion
    // to the supplied span and reject instead of copying a partial string.
    [[nodiscard]] std::string_view readText(std::span<char> buffer) {
        buffer = buffer.first(std::min(buffer.size(), kMaxBytes));
        if (buffer.empty()) return {};
        const size_t size = readUtf8(buffer);
        if (size == 0 || size > buffer.size()) return {};
        const std::string_view text(buffer.data(), size);
        return utf::isValid(text) ? text : std::string_view{};
    }

    // Invalid or oversize writes return false and leave the clipboard unchanged.
    [[nodiscard]] bool writeText(std::string_view text) {
        return text.size() <= kMaxBytes && utf::isValid(text) && writeUtf8(text);
    }

private:
    virtual size_t readUtf8(std::span<char> buffer) = 0;
    virtual bool writeUtf8(std::string_view text) = 0;
};

}  // namespace motchi::ui