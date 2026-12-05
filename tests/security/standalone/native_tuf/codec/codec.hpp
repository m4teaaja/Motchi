#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace motchi::native_tuf::codec {

using Json = nlohmann::json;
inline constexpr std::size_t kMaxRecordBytes = 65536;
inline constexpr std::size_t kMaxMarkerBytes = 512;
inline constexpr unsigned kMaxJsonDepth = 8;

struct ClockPolicy final {
    std::int64_t earliest{};
    std::int64_t latest{};
    std::int64_t maxRegression{};
};
struct Identity final { std::int64_t version{}; std::string sha256; std::int64_t length{}; };
struct Failure final {
    std::string_view category;
    std::string_view stage;
#ifdef MOTCHI_CODEC_TESTING
    std::string_view diagnostic;
#endif
};
template<class T> struct Result final { std::optional<T> value; std::optional<Failure> failure; };

struct NormalOperations final {};
struct RotateRootOnly final { Identity immediateSuccessor; };
using OperationRestriction = std::variant<NormalOperations, RotateRootOnly>;
struct LoadedState final {
    Json record;
    OperationRestriction restriction;
};

// The chain is authenticated by the caller and must start at its trusted initial root.
// The returned restriction must be enforced before dispatching any state operation.
Result<LoadedState> LoadState(const std::vector<std::uint8_t>& markerBytes,
                              const std::vector<std::uint8_t>& recordBytes,
                              const ClockPolicy& clock,
                              std::string_view requestedEnvironment,
                              const std::vector<Identity>& authenticatedRootChain);
Result<Json> ParseEnrollmentMarker(const std::vector<std::uint8_t>& bytes);
Result<std::vector<std::uint8_t>> SerializeRecord(const Json& value, const ClockPolicy& clock);
Result<std::vector<std::uint8_t>> SerializeEnrollmentMarker(const Json& value);

#ifdef MOTCHI_CODEC_TESTING
std::string_view DiagnosticForTest(const Failure& failure) noexcept;
#endif

} // namespace motchi::native_tuf::codec
