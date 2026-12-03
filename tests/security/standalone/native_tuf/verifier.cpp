#include "metadata.hpp"
#include "state/state.hpp"

#include <sodium.h>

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
namespace state = motchi::native_tuf::state;

constexpr std::size_t kMaxCorpusBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxPayloadBytes = 128U * 1024U * 1024U;
constexpr std::size_t kReadChunkBytes = 64U * 1024U;

std::string readBounded(std::istream& input, std::string_view source) {
    std::string result;
    std::array<char, kReadChunkBytes> chunk{};
    while (input) {
        input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = input.gcount();
        if (count < 0) throw std::runtime_error("failed reading Go parity corpus");
        const auto size = static_cast<std::size_t>(count);
        if (size > kMaxCorpusBytes - result.size()) {
            throw std::runtime_error(std::string(source) + " exceeds byte bound");
        }
        result.append(chunk.data(), size);
    }
    if (!input.eof() || result.empty()) throw std::runtime_error(std::string("failed reading ") + std::string(source));
    return result;
}

std::string readBoundedFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open Go parity corpus");
    return readBounded(file, "Go parity corpus");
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
        || length == 0U || length > kMaxPayloadBytes) {
        throw std::runtime_error("invalid payload base64");
    }
    result.resize(length);
    std::vector<char> encoded(((length + 2U) / 3U) * 4U + 1U);
    sodium_bin2base64(encoded.data(), encoded.size(), result.data(), result.size(),
        sodium_base64_VARIANT_ORIGINAL);
    if (text != encoded.data()) throw std::runtime_error("noncanonical payload base64");
    return result;
}

struct NativeResult {
    std::string stage = "metadata";
    std::string error;
    int targetRequests = 0;
    Json state = Json::object();
    Json verified = nullptr;

    Json toJson() const {
        return Json{{"stage", stage}, {"error", error}, {"targetRequests", targetRequests},
            {"state", state}, {"verified", verified}};
    }
};

NativeResult runVector(const Json& input) {
    NativeResult result;
    try {
        MetadataIdentity enrolled = MetadataIdentity::fromJson(input.at("state").at("root"));
        const auto currentState = state::StateFromGoJson(input.at("state"));
        const auto clock = state::ClockFromGoJson(input.at("clock"));
        if (!currentState || !clock) {
            result.stage = "preflight";
            result.error = "invalid";
            result.state = input.at("state");
            return result;
        }
        result.state = *currentState;
        const auto operationNow = motchi::native_tuf::parseEffectiveTime(input.at("now"));
        constexpr std::int64_t billion = 1'000'000'000LL;
        if (operationNow.unixSeconds > std::numeric_limits<std::int64_t>::max() / billion
            || operationNow.unixSeconds < std::numeric_limits<std::int64_t>::min() / billion) {
            result.stage = "clock";
            result.error = "clock";
            return result;
        }
        const std::int64_t baseNano = operationNow.unixSeconds * billion;
        if (baseNano > std::numeric_limits<std::int64_t>::max() - operationNow.nanoseconds) {
            result.stage = "clock";
            result.error = "clock";
            return result;
        }
        const std::int64_t operationNowNano = baseNano + operationNow.nanoseconds;
        const std::string environment = input.at("host").at("Environment").get<std::string>();
        const auto previousRoot = input.find("rootBefore");
        if (previousRoot != input.end() && !previousRoot->is_null()
            && previousRoot->is_string() && !previousRoot->get_ref<const std::string&>().empty()) {
            const auto rotation = motchi::native_tuf::rotateMetadata(input, enrolled);
            const state::AuthenticatedRootRotation authenticated{
                rotation.previousRoot.toJson(), rotation.nextRoot.toJson()};
            const state::Outcome rotated = state::rotateRoot(*currentState, *clock,
                operationNowNano, environment, authenticated);
            if (!rotated.accepted) {
                result.stage = "rotation";
                result.error = rotated.error;
                result.state = rotated.state;
                return result;
            }
            result.state = rotated.state;
            enrolled = rotation.nextRoot;
        }
        const std::int64_t lastTrustedNano = result.state.at("lastTrustedUnixNano").get<std::int64_t>();
        const auto effective = state::effectiveTrustedNano(*clock, operationNowNano, lastTrustedNano);
        if (!effective) {
            result.stage = "clock";
            result.error = "clock";
            return result;
        }
        const auto verified = motchi::native_tuf::verifyMetadata(input, enrolled,
            motchi::native_tuf::EffectiveTime{*effective / billion, static_cast<std::int32_t>(*effective % billion)});
        result.verified = verified.goJson;
        const auto stateVerified = state::VerifiedFromGoJson(result.verified);
        if (!stateVerified) {
            result.stage = "preflight";
            result.error = "invalid";
            return result;
        }
        const state::Outcome preflight = state::checkApplicable(result.state, *clock,
            operationNowNano, environment, *stateVerified);
        if (!preflight.accepted) {
            result.stage = "preflight";
            result.error = preflight.error;
            result.state = preflight.state;
            return result;
        }
        result.targetRequests = 1;
        const std::string observedPath = input.at("observedPath").get<std::string>();
        const auto payload = decodeBase64Payload(input.at("payload"));
        motchi::native_tuf::verifyBytes(observedPath, payload, verified);
        const state::Outcome accepted = state::acceptApplicable(result.state, *clock,
            operationNowNano, environment, *stateVerified);
        if (!accepted.accepted) {
            result.stage = "commit";
            result.error = accepted.error;
            result.state = accepted.state;
            return result;
        }
        result.state = accepted.state;
        result.stage = "accepted";
    } catch (const VerificationError& error) {
        result.stage = error.phase() == "rotation" ? "rotation"
            : error.phase() == "payload" ? "payload" : "metadata";
        result.error = error.category();
    } catch (const std::exception&) {
        result.stage = "metadata";
        result.error = "metadata";
    }
    return result;
}

void compareVector(const Json& vector, std::size_t& compared, std::size_t& accepted,
                   std::size_t& payloadChecks) {
    const std::string name = vector.at("name").get<std::string>();
    const Json& input = vector.at("input");
    const NativeResult actual = runVector(input);

    // Compare the oracle only after verification; it never supplies verification inputs.
    const Json& expected = vector.at("expected");
    const std::string expectedStage = expected.at("stage").get<std::string>();
    const std::string expectedError = expected.at("error").get<std::string>();
    const int expectedRequests = expected.at("targetRequests").get<int>();
    const Json expectedVerified = expected.at("verified");
    const Json expectedState = expected.at("state");
    if (actual.stage != expectedStage || actual.error != expectedError
        || actual.targetRequests != expectedRequests || actual.verified != expectedVerified
        || actual.state != expectedState) {
        throw std::runtime_error(name + ": Go/native mismatch; Go expected "
            + expectedStage + "/" + expectedError + ", native observed "
            + actual.stage + "/" + actual.error + " (state/target request/verified mismatch)");
    }
    if (actual.stage == "accepted") ++accepted;
    if (actual.stage == "payload") ++payloadChecks;
    ++compared;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || sodium_init() < 0
        || std::string_view(sodium_version_string()) != "1.0.22") {
        std::cerr << "usage: native_tuf_profile_test <Go parity corpus|--parity-stdin|--role-work|--aggregate-work>; expected libsodium 1.0.22\n";
        return 2;
    }
    try {
        if (std::string_view(argv[1]) == "--role-work") {
            motchi::native_tuf::measureRoleWork(std::cout);
            return 0;
        }
        if (std::string_view(argv[1]) == "--aggregate-work") {
            const std::string raw = readBounded(std::cin, "aggregate workload input");
            const Json input = Json::parse(raw);
            std::cout << motchi::native_tuf::measureAggregateWork(input, raw.size()).dump() << '\n';
            return 0;
        }
        motchi::native_tuf::verifyParserBounds();
        motchi::native_tuf::verifyPayloadHashChecks();
        if (std::string_view(argv[1]) == "--parity-stdin") {
            const Json input = Json::parse(readBounded(std::cin, "Go parity input"));
            std::cout << runVector(input).toJson().dump() << '\n';
            return 0;
        }
        const std::string raw = readBoundedFile(argv[1]);
        const Json vectors = Json::parse(raw);
        if (!vectors.is_array() || vectors.empty()) {
            throw std::runtime_error("Go parity corpus must be a nonempty array");
        }
        std::size_t compared = 0;
        std::size_t accepted = 0;
        std::size_t payloadChecks = 0;
        for (const Json& vector : vectors) compareVector(vector, compared, accepted, payloadChecks);
        if (compared != vectors.size()) {
            throw std::runtime_error("incomplete differential inventory");
        }
        std::cout << "PASS: " << compared << " complete metadata/state/payload vectors match the Go oracle\n";
        std::cout << "PASS: " << accepted << " accepted results preserve exact Go Verified JSON and state\n";
        std::cout << "PASS: " << payloadChecks << " payload failures reject exact path/hash/length substitutions\n";
        std::cout << "PASS: canonicalization, target SHA-256/SHA-512, and bounded JSON self-checks\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
