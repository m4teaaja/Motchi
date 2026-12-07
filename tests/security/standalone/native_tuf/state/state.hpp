#pragma once

#include <cstdint>
#include <compare>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace motchi::native_tuf::state {

using Json = nlohmann::json;

struct ClockPolicy final {
    std::int64_t earliestUnixNano{};
    std::int64_t latestUnixNano{};
    std::int64_t maxRegressionNano{};
};

struct Instant final {
    std::int64_t unixSeconds{};
    std::int32_t nanoseconds{};
    friend auto operator<=>(const Instant&, const Instant&) = default;
};

struct MetadataIdentity final {
    std::int64_t version{};
    std::string sha256;
    std::int64_t length{};
};

struct Verified final {
    MetadataIdentity root;
    Json identity;
    Json custom;
    Json applicability;
    Json roles;
    Instant expires;
    Instant applicabilityExpires;
    std::string applicabilityExpiresAt;
};

// Produced only after the metadata provider has authenticated each rotation
// step under both the prior and next root thresholds. This state component
// checks continuity and never authenticates metadata itself.
struct AuthenticatedRootRotation final {
    Json previousRoot;
    Json nextRoot;
};

struct Outcome final {
    bool accepted{};
    std::string error; // "", "invalid", "rollback", "clock", or "expired"
    Json state;
};

// Adapters for Go releasepolicy.State, ClockPolicy and nativeParityVerified.
// Go times are RFC3339Nano and become exact Unix nanoseconds.
std::optional<Json> StateFromGoJson(const Json& value);
std::optional<ClockPolicy> ClockFromGoJson(const Json& value);
std::optional<Verified> VerifiedFromGoJson(const Json& value);
std::optional<Instant> GoTimeToInstant(std::string_view value);
std::optional<std::int64_t> GoTimeToUnixNano(std::string_view value);

std::optional<std::int64_t> effectiveTrustedNano(const ClockPolicy& clock,
                                                std::int64_t operationNowNano,
                                                std::int64_t lastTrustedNano);

Outcome checkApplicable(const Json& state, const ClockPolicy& clock,
                        std::int64_t operationNowNano, std::string_view environment,
                        const Verified& verified);
Outcome acceptApplicable(const Json& state, const ClockPolicy& clock,
                         std::int64_t operationNowNano, std::string_view environment,
                         const Verified& verified);
Outcome rotateRoot(const Json& state, const ClockPolicy& clock,
                   std::int64_t operationNowNano, std::string_view environment,
                   const AuthenticatedRootRotation& rotation);

} // namespace motchi::native_tuf::state
