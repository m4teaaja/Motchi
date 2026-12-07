#include "metadata.hpp"
#include "state/state.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using motchi::native_tuf::Json;
using motchi::native_tuf::MetadataIdentity;
using motchi::native_tuf::VerificationError;
namespace trust = motchi::native_tuf::state;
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

NativeResult runVector(const Json& input) {
    NativeResult result;
    result.state = input.at("state");
    const auto fail = [&](const std::string& stage, const std::string& error) {
        result.stage = stage;
        result.error = error;
        return result;
    };
    try {
        const auto adaptedState = trust::StateFromGoJson(result.state);
        if (!adaptedState) return fail("metadata", "metadata");
        result.state = *adaptedState;
        std::optional<trust::ClockPolicy> clock;
        std::optional<std::int64_t> operationNow;
        const auto readClock = [&]() {
            try {
                clock = trust::ClockFromGoJson(input.at("clock"));
                operationNow = trust::GoTimeToUnixNano(input.at("now").get<std::string>());
                return clock.has_value() && operationNow.has_value();
            } catch (const std::exception&) {
                clock.reset();
                operationNow.reset();
                return false;
            }
        };
        MetadataIdentity enrolled = MetadataIdentity::fromJson(result.state.at("root"));
        const auto before = input.find("rootBefore");
        if (before != input.end() && !before->is_null() && before->is_string()
            && !before->get_ref<const std::string&>().empty()) {
            try {
                const auto rotation = motchi::native_tuf::rotateMetadata(input, enrolled);
                if (rotation.previousRoot.toJson() != enrolled.toJson()) throw VerificationError("rotation", "binding");
                if (!readClock()) return fail("rotation", "clock");
                const std::string stateEnvironment = result.state.at("environment").get<std::string>();
                const auto rotated = trust::rotateRoot(result.state, *clock, *operationNow, stateEnvironment,
                    trust::AuthenticatedRootRotation{rotation.previousRoot.toJson(), rotation.nextRoot.toJson()});
                if (!rotated.accepted) return fail("rotation", rotated.error);
                result.state = rotated.state;
                enrolled = rotation.nextRoot;
            } catch (const VerificationError& error) {
                return fail("rotation", mapPolicyError(error.category()));
            }
        }

        if ((!clock || !operationNow) && !readClock()) return fail("clock", "clock");
        const std::string environment = input.at("host").at("Environment").get<std::string>();
        const std::int64_t lastTrusted = result.state.at("lastTrustedUnixNano").get<std::int64_t>();
        const auto effectiveNano = trust::effectiveTrustedNano(*clock, *operationNow, lastTrusted);
        if (!effectiveNano) return fail("clock", "clock");
        const Clock effective{*effectiveNano / 1'000'000'000LL,
            static_cast<std::int32_t>(*effectiveNano % 1'000'000'000LL)};
        motchi::native_tuf::VerifiedTarget verified;
        try {
            verified = motchi::native_tuf::verifyMetadata(input, enrolled, effective);
            result.verified = verified.goJson;
        } catch (const VerificationError& error) {
            return fail("metadata", mapPolicyError(error.category()));
        }

        const auto stateVerified = trust::VerifiedFromGoJson(verified.goJson);
        if (!stateVerified) return fail("preflight", "invalid");
        const trust::Outcome preflight = trust::checkApplicable(result.state, *clock, *operationNow,
            environment, *stateVerified);
        if (!preflight.accepted) return fail("preflight", preflight.error);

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

        const trust::Outcome accepted = trust::acceptApplicable(result.state, *clock, *operationNow,
            environment, *stateVerified);
        if (!accepted.accepted) return fail("commit", accepted.error);
        result.state = accepted.state;
        result.stage = "accepted";
        return result;
    } catch (const VerificationError& error) {
        return fail(error.phase() == "payload" ? "payload" : "metadata", mapPolicyError(error.category()));
    } catch (const std::exception&) {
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
