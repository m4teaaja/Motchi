#include "metadata.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using motchi::native_tuf::Json;
using motchi::native_tuf::MetadataIdentity;
using motchi::native_tuf::VerificationError;
using Clock = motchi::native_tuf::EffectiveTime;

constexpr std::size_t kMaxCorpusBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxPayloadBytes = 128U * 1024U * 1024U;
constexpr std::size_t kReadChunkBytes = 64U * 1024U;

std::string readBounded(std::istream& stream, std::size_t maximum, std::string_view what) {
    std::string result;
    std::array<char, kReadChunkBytes> chunk{};
    while (stream) {
        stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = stream.gcount();
        if (count < 0) throw std::runtime_error("failed reading " + std::string(what));
        const auto size = static_cast<std::size_t>(count);
        if (size > maximum - result.size()) throw std::runtime_error(std::string(what) + " exceeds byte bound");
        result.append(chunk.data(), size);
    }
    if (!stream.eof() || result.empty()) throw std::runtime_error("failed reading " + std::string(what));
    return result;
}

std::string readBoundedFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open Go parity corpus");
    return readBounded(file, kMaxCorpusBytes, "Go parity corpus");
}

std::vector<unsigned char> decodeBase64Payload(const Json& value) {
    if (!value.is_string()) throw std::runtime_error("payload is not base64 text");
    const std::string text = value.get<std::string>();
    if (text.empty() || text.size() > ((kMaxPayloadBytes + 2U) / 3U) * 4U + 4U) {
        throw std::runtime_error("payload exceeds byte bound");
    }
    std::vector<unsigned char> result((text.size() / 4U + 1U) * 3U);
    std::size_t length = 0;
    if (sodium_base642bin(result.data(), result.size(), text.data(), text.size(),
            nullptr, &length, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0
        || length == 0U || length > kMaxPayloadBytes) throw std::runtime_error("invalid payload base64");
    result.resize(length);
    std::vector<char> encoded(((length + 2U) / 3U) * 4U + 1U);
    sodium_bin2base64(encoded.data(), encoded.size(), result.data(), result.size(), sodium_base64_VARIANT_ORIGINAL);
    if (text != encoded.data()) throw std::runtime_error("noncanonical payload base64");
    return result;
}

std::int64_t epochNanos(Clock time) {
    constexpr std::int64_t kBillion = 1'000'000'000;
    if (time.unixSeconds > std::numeric_limits<std::int64_t>::max() / kBillion
        || time.unixSeconds < std::numeric_limits<std::int64_t>::min() / kBillion) {
        throw std::overflow_error("trusted clock exceeds Unix nanosecond range");
    }
    return time.unixSeconds * kBillion + time.nanoseconds;
}

bool durationExceeds(Clock end, Clock start, std::int64_t limitNanos) {
    constexpr std::int64_t kBillion = 1'000'000'000;
    std::int64_t seconds = end.unixSeconds - start.unixSeconds;
    std::int64_t nanos = static_cast<std::int64_t>(end.nanoseconds) - start.nanoseconds;
    if (nanos < 0) {
        --seconds;
        nanos += kBillion;
    }
    if (seconds < 0) return false;
    if (seconds > limitNanos / kBillion) return true;
    return seconds * kBillion + nanos > limitNanos;
}

std::string mapPolicyError(std::string_view category) {
    if (category == "expired") return "expired";
    if (category == "rollback") return "rollback";
    if (category == "clock") return "clock";
    if (category == "binding") return "binding";
    if (category == "signature") return "signature";
    if (category == "target") return "target";
    if (category == "invalid") return "invalid";
    return "metadata";
}

struct NativeResult {
    std::string stage = "metadata";
    std::string error;
    int targetRequests = 0;
    Json state;
    Json verified = nullptr;
};

bool advances(const Json& candidate, const Json& old) {
    const auto cv = candidate.at("version").get<std::int64_t>();
    const auto ov = old.at("version").get<std::int64_t>();
    return cv > ov || candidate == old;
}

bool advancesShared(const Json& candidate, const Json& old) {
    return advances(candidate.at("root"), old.at("root"))
        && advances(candidate.at("timestamp"), old.at("timestamp"))
        && advances(candidate.at("snapshot"), old.at("snapshot"))
        && advances(candidate.at("targets"), old.at("targets"));
}

bool sameApplicable(const Json& old, const Json& app) {
    return old.at("assignmentTarget") == app.at("AssignmentTarget")
        && old.at("target") == app.at("Target")
        && old.at("promotionOrdinal") == app.at("Promotion")
        && old.at("channelRole") == app.at("ChannelRole")
        && old.at("applicabilityExpiresAt") == app.at("Expires");
}

void rollbackIf(bool condition) {
    if (condition) throw VerificationError("preflight", "rollback");
}

void checkApplicableFloor(const Json& state, const Json& roles, const Json& target,
                          const Json& custom, const Json& app) {
    if (roles.at("root") != state.at("root")) throw VerificationError("preflight", "rollback");
    for (auto it = state.at("accepted").begin(); it != state.at("accepted").end(); ++it) {
        if (!advancesShared(roles, it.value().at("roles"))) throw VerificationError("preflight", "rollback");
    }
    const auto channel = custom.at("channel").get<std::string>();
    const auto& accepted = state.at("accepted");
    const auto oldAccepted = accepted.find(channel);
    if (oldAccepted != accepted.end()) {
        const Json& old = *oldAccepted;
        const auto promotion = custom.at("promotionOrdinal").get<std::int64_t>();
        const auto oldPromotion = old.at("promotionOrdinal").get<std::int64_t>();
        const Json& channelRole = roles.at("channel");
        const Json& oldRole = old.at("roles").at("channel");
        rollbackIf(promotion < oldPromotion || !advances(channelRole, oldRole)
            || (promotion == oldPromotion && (target != old.at("target") || channelRole != oldRole))
            || (promotion > oldPromotion && channelRole.at("version") <= oldRole.at("version")));
    }
    const auto& floors = state.at("applicability");
    const auto oldFloor = floors.find(channel);
    if (oldFloor != floors.end()) {
        const Json& old = *oldFloor;
        const auto promotion = custom.at("promotionOrdinal").get<std::int64_t>();
        const auto oldPromotion = old.at("promotionOrdinal").get<std::int64_t>();
        rollbackIf(promotion < oldPromotion || (promotion == oldPromotion && !sameApplicable(old, app))
            || (promotion > oldPromotion && roles.at("channel").at("version") <= old.at("channelRole").at("version")));
    } else if (oldAccepted != accepted.end()
        && custom.at("promotionOrdinal") == oldAccepted->at("promotionOrdinal")) {
        rollbackIf(target != oldAccepted->at("target") || roles.at("channel") != oldAccepted->at("roles").at("channel"));
    }
}

Clock checkClock(const Json& input, std::int64_t lastTrusted) {
    const Clock now = motchi::native_tuf::parseEffectiveTime(input.at("now"));
    const Json& policy = input.at("clock");
    const Clock earliest = motchi::native_tuf::parseEffectiveTime(policy.at("Earliest"));
    const Clock latest = motchi::native_tuf::parseEffectiveTime(policy.at("Latest"));
    const auto maxRegression = policy.at("MaxRegression").get<std::int64_t>();
    if (earliest < Clock{1, 0} || latest <= earliest || maxRegression < 0
        || !durationExceeds(latest, earliest, maxRegression) || now < earliest || now > latest) {
        throw VerificationError("clock", "clock");
    }
    Clock effective = now;
    if (lastTrusted != 0) {
        constexpr std::int64_t kBillion = 1'000'000'000;
        const Clock floor{lastTrusted / kBillion, static_cast<std::int32_t>(lastTrusted % kBillion)};
        if (floor < earliest || floor > latest || (floor > now && durationExceeds(floor, now, maxRegression))) {
            throw VerificationError("clock", "clock");
        }
        effective = std::max(now, floor);
    }
    return effective;
}

NativeResult runVector(const Json& input) {
    NativeResult result;
    result.state = input.at("state");
    const Json originalState = result.state;
    const auto fail = [&](const std::string& stage, const std::string& error) {
        result.stage = stage;
        result.error = error;
        return result;
    };
    try {
        MetadataIdentity enrolled = MetadataIdentity::fromJson(result.state.at("root"));
        const auto before = input.find("rootBefore");
        if (before != input.end() && !before->is_null() && before->is_string()
            && !before->get_ref<const std::string&>().empty()) {
            try {
                const auto rotation = motchi::native_tuf::rotateMetadata(input, enrolled);
                if (rotation.previousRoot.toJson() != enrolled.toJson()) throw VerificationError("rotation", "binding");
                const Clock rotationTime = checkClock(input, result.state.at("lastTrustedUnixNano").get<std::int64_t>());
                if ((rotation.nextRoot.version == enrolled.version && rotation.nextRoot.sha256 == enrolled.sha256
                        && rotation.nextRoot.length == enrolled.length)
                    || rotation.nextRoot.version != enrolled.version + 1) {
                    throw VerificationError("rotation", "rollback");
                }
                result.state["root"] = rotation.nextRoot.toJson();
                result.state["lastTrustedUnixNano"] = epochNanos(rotationTime);
                enrolled = rotation.nextRoot;
            } catch (const VerificationError& error) {
                return fail("rotation", mapPolicyError(error.category()));
            }
        }

        Clock effective;
        try {
            effective = checkClock(input, result.state.at("lastTrustedUnixNano").get<std::int64_t>());
        } catch (const VerificationError& error) {
            return fail("clock", mapPolicyError(error.category()));
        }
        motchi::native_tuf::VerifiedTarget verified;
        try {
            verified = motchi::native_tuf::verifyMetadata(input, enrolled, effective);
            result.verified = verified.goJson;
        } catch (const VerificationError& error) {
            return fail("metadata", mapPolicyError(error.category()));
        }

        const Json& target = verified.goJson.at("identity");
        const Json& custom = verified.goJson.at("custom");
        const Json& roles = verified.goJson.at("roles");
        const Json& app = verified.goJson.at("applicability");
        if (result.state.at("environment") != input.at("host").at("Environment")) {
            return fail("preflight", "invalid");
        }
        try {
            checkApplicableFloor(result.state, roles, target, custom, app);
        } catch (const VerificationError& error) {
            result.stage = "preflight";
            result.error = mapPolicyError(error.category());
            return result;
        }
        const Clock expires = motchi::native_tuf::parseEffectiveTime(verified.goJson.at("expires"));
        if (effective >= expires) return fail("preflight", "expired");

        result.targetRequests = 1;
        try {
            const auto payload = decodeBase64Payload(input.at("payload"));
            motchi::native_tuf::verifyBytes(input.at("observedPath").get<std::string>(), payload, verified);
        } catch (const VerificationError& error) {
            result.stage = "payload";
            result.error = mapPolicyError(error.category());
            return result;
        } catch (const std::exception&) {
            result.stage = "payload";
            result.error = "target";
            return result;
        }

        const auto channel = custom.at("channel").get<std::string>();
        const auto acceptedAt = epochNanos(effective);
        result.state["lastTrustedUnixNano"] = acceptedAt;
        result.state["accepted"][channel] = Json{
            {"target", target}, {"promotionOrdinal", custom.at("promotionOrdinal")},
            {"channel", channel}, {"roles", roles}, {"acceptedAtUnixNano", acceptedAt}};
        result.state["applicability"][channel] = Json{
            {"assignmentTarget", app.at("AssignmentTarget")}, {"target", target},
            {"promotionOrdinal", custom.at("promotionOrdinal")},
            {"channelRole", roles.at("channel")}, {"applicabilityExpiresAt", app.at("Expires")}};
        result.stage = "accepted";
        return result;
    } catch (const VerificationError& error) {
        result.state = originalState;
        return fail(error.phase() == "payload" ? "payload" : "metadata", mapPolicyError(error.category()));
    } catch (const std::exception&) {
        result.state = originalState;
        return fail("metadata", "metadata");
    }
}

void compareVector(const Json& vector, std::size_t& compared, std::size_t& accepted,
                   std::size_t& payloadChecks) {
    const NativeResult actual = runVector(vector.at("input"));
    const Json& expected = vector.at("expected");
    if (actual.stage != expected.at("stage").get<std::string>()
        || actual.error != expected.at("error").get<std::string>()
        || actual.targetRequests != expected.at("targetRequests").get<int>()
        || actual.state != expected.at("state") || actual.verified != expected.at("verified")) {
        throw std::runtime_error(vector.at("name").get<std::string>()
            + ": composed Go/native mismatch; Go expected "
            + expected.at("stage").get<std::string>() + "/" + expected.at("error").get<std::string>()
            + ", native observed " + actual.stage + "/" + actual.error);
    }
    if (actual.stage == "accepted") ++accepted;
    if (actual.stage == "payload") ++payloadChecks;
    ++compared;
}

} // namespace

int main(int argc, char** argv) {
    if (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22") {
        std::cerr << "expected libsodium 1.0.22\n";
        return 2;
    }
    try {
        motchi::native_tuf::verifyParserBounds();
        if (argc == 2 && std::string_view(argv[1]) == "--parity-stdin") {
            const std::string raw = readBounded(std::cin, kMaxCorpusBytes, "parity request");
            const NativeResult result = runVector(Json::parse(raw));
            std::cout << Json{{"stage", result.stage}, {"error", result.error},
                {"targetRequests", result.targetRequests}, {"state", result.state},
                {"verified", result.verified}}.dump() << '\n';
            return 0;
        }
        if (argc != 2) throw std::runtime_error("usage: native_tuf_profile_test <Go parity corpus> or --parity-stdin");
        const std::string raw = readBoundedFile(argv[1]);
        const Json vectors = Json::parse(raw);
        if (!vectors.is_array() || vectors.size() != 31U) throw std::runtime_error("Go parity corpus case count changed");
        std::size_t compared = 0, accepted = 0, payloadChecks = 0;
        for (const Json& vector : vectors) compareVector(vector, compared, accepted, payloadChecks);
        if (compared != 31U || accepted != 6U || payloadChecks != 3U) {
            throw std::runtime_error("composed differential inventory changed");
        }
        std::cout << "PASS: " << compared << " composed metadata, clock, state, and payload vectors match the Go oracle\n";
        std::cout << "PASS: " << accepted << " accepted graphs commit exact in-memory state\n";
        std::cout << "PASS: " << payloadChecks << " payload failures reject before state acceptance\n";
        std::cout << "PASS: bounded JSON depth, duplicate-member, metadata-size, corpus-read, and stdin-read checks\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
