#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <compare>
#include <cstdint>
#include <iosfwd>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace motchi::native_tuf {

using Json = nlohmann::json;
struct EffectiveTime final {
    std::int64_t unixSeconds{};
    std::int32_t nanoseconds{};
    auto operator<=>(const EffectiveTime&) const = default;
};

EffectiveTime parseEffectiveTime(const Json& value);

struct MetadataIdentity {
    std::int64_t version{};
    std::string sha256;
    std::int64_t length{};

    Json toJson() const;
    static MetadataIdentity fromJson(const Json& value);
};

struct RootRotation {
    MetadataIdentity previousRoot;
    MetadataIdentity nextRoot;
};

struct SignatureWork final {
    std::size_t signatureChecks{};
    std::size_t signedBytesChecked{};
    std::size_t metadataBytesParsed{};
    std::size_t canonicalBytesProduced{};
    std::map<std::string, std::size_t> checksByPhase;
};

struct VerifiedTarget {
    // This is the Go VerifiedTarget's wire shape used by native parity tests.
    Json goJson;
    std::string repoPath;
    std::string sha256;
    std::map<std::string, std::string> hashes;
    std::int64_t length{};
};

class VerificationError final : public std::runtime_error {
public:
    VerificationError(std::string phase, std::string category);
    const std::string& phase() const noexcept { return phase_; }
    const std::string& category() const noexcept { return category_; }

private:
    std::string phase_;
    std::string category_;
};

// input uses the JSON encoding emitted by tests/security/release/tuf's Go
// oracle. `enrolled` is independently supplied trusted state, never read from
// the input when deciding whether root bytes are trusted.
RootRotation rotateMetadata(const Json& input, const MetadataIdentity& enrolled,
                            SignatureWork* work = nullptr);
VerifiedTarget verifyMetadata(const Json& input, const MetadataIdentity& enrolled,
                              EffectiveTime effectiveTime, SignatureWork* work = nullptr);
Json measureAggregateWork(const Json& input, std::size_t requestBytesParsed);
void verifyBytes(std::string_view repoPath, std::span<const unsigned char> payload,
                const VerifiedTarget& verified);
void verifyParserBounds();
void verifyPayloadHashChecks();
void measureRoleWork(std::ostream& out);

} // namespace motchi::native_tuf
