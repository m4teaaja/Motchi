#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace motchi::native_tuf {
namespace raw_json_detail {

inline bool whitespace(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

inline void skipWhitespace(std::string_view input, std::size_t& position) noexcept {
    while (position < input.size() && whitespace(input[position])) ++position;
}

// Finds a string token's end while remaining safe for truncated or malformed input.
inline std::optional<std::size_t> stringEnd(std::string_view input,
                                            std::size_t start) noexcept {
    if (start >= input.size() || input[start] != '"') return std::nullopt;
    for (std::size_t i = start + 1U; i < input.size(); ++i) {
        if (input[i] == '\\') {
            if (++i >= input.size()) return std::nullopt;
        } else if (input[i] == '"') {
            return i + 1U;
        }
    }
    return std::nullopt;
}

inline std::optional<std::size_t> valueEnd(std::string_view input,
                                           std::size_t start) noexcept {
    if (start >= input.size()) return std::nullopt;
    if (input[start] == '"') return stringEnd(input, start);

    if (input[start] == '{' || input[start] == '[') {
        // The upstream strict parser caps JSON nesting at 24. This fixed stack
        // also makes malformed/truncated input safe without allocating.
        constexpr std::size_t kMaxDepth = 24U;
        std::array<char, kMaxDepth> closes{};
        std::size_t depth = 1U;
        closes[0] = input[start] == '{' ? '}' : ']';
        for (std::size_t i = start + 1U; i < input.size(); ++i) {
            const char ch = input[i];
            if (ch == '"') {
                const auto end = stringEnd(input, i);
                if (!end) return std::nullopt;
                i = *end - 1U;
            } else if (ch == '{' || ch == '[') {
                if (depth == kMaxDepth) return std::nullopt;
                closes[depth++] = ch == '{' ? '}' : ']';
            } else if (ch == '}' || ch == ']') {
                if (depth == 0U || closes[depth - 1U] != ch) return std::nullopt;
                if (--depth == 0U) return i + 1U;
            }
        }
        return std::nullopt;
    }

    std::size_t end = start;
    while (end < input.size() && !whitespace(input[end])
           && input[end] != ',' && input[end] != '}' && input[end] != ']') {
        ++end;
    }
    if (end == start) return std::nullopt;
    return end;
}

inline std::optional<bool> keyEquals(std::string_view input, std::size_t start,
                                     std::string_view key,
                                     std::size_t& afterKey) {
    const auto end = stringEnd(input, start);
    if (!end) return std::nullopt;
    try {
        const auto decoded = nlohmann::json::parse(input.substr(start, *end - start));
        if (!decoded.is_string()) return std::nullopt;
        afterKey = *end;
        return decoded.get_ref<const nlohmann::json::string_t&>() == key;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

} // namespace raw_json_detail

// Returns the original byte span of a direct child value. `object` must be a
// complete strict-JSON object already validated by the caller; this function
// still bounds every scan and never indexes beyond the supplied view.
inline std::optional<std::string_view> rawJsonMember(std::string_view object,
                                                     std::string_view key) {
    using namespace raw_json_detail;
    std::size_t position = 0U;
    skipWhitespace(object, position);
    if (position >= object.size() || object[position++] != '{') return std::nullopt;

    for (;;) {
        skipWhitespace(object, position);
        if (position >= object.size() || object[position] == '}') return std::nullopt;
        std::size_t afterKey = 0U;
        const auto matches = keyEquals(object, position, key, afterKey);
        if (!matches) return std::nullopt;
        position = afterKey;
        skipWhitespace(object, position);
        if (position >= object.size() || object[position++] != ':') return std::nullopt;
        skipWhitespace(object, position);

        const std::size_t valueStart = position;
        const auto end = valueEnd(object, valueStart);
        if (!end) return std::nullopt;
        if (*matches) return object.substr(valueStart, *end - valueStart);

        position = *end;
        skipWhitespace(object, position);
        if (position >= object.size() || object[position] != ',') return std::nullopt;
        ++position;
    }
}

} // namespace motchi::native_tuf
