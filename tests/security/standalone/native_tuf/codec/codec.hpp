#pragma once

#include <cstdint>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace motchi::native_tuf::codec {

using Json = nlohmann::json;
inline constexpr std::size_t kMaxRecordBytes = 65536;
inline constexpr std::size_t kMaxMarkerBytes = 512;

struct ClockPolicy final {
    std::int64_t earliest{};
    std::int64_t latest{};
    std::int64_t maxRegression{};
};
struct Identity final { std::int64_t version{}; std::string sha256; std::int64_t length{}; };
struct Binding final { std::string environment; Identity recordRoot; std::vector<Identity> authenticatedRootChain; };
struct Failure final { std::string category; std::string stage; };
template<class T> struct Result final { std::optional<T> value; std::optional<Failure> failure; };

Result<Json> ParseRecord(const std::vector<std::uint8_t>& bytes, const ClockPolicy& clock,
                         const Binding& binding);
Result<Json> ParseEnrollmentMarker(const std::vector<std::uint8_t>& bytes);
Result<std::vector<std::uint8_t>> SerializeRecord(const Json& value, const ClockPolicy& clock);
Result<std::vector<std::uint8_t>> SerializeEnrollmentMarker(const Json& value);

} // namespace motchi::native_tuf::codec
