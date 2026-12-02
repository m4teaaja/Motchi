#include "metadata.hpp"

#include <sodium.h>

#include <array>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using motchi::native_tuf::Json;
using motchi::native_tuf::MetadataIdentity;
using motchi::native_tuf::VerificationError;

constexpr std::size_t kMaxCorpusBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxPayloadBytes = 128U * 1024U * 1024U;
constexpr std::size_t kReadChunkBytes = 64U * 1024U;

std::string readBoundedFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open Go parity corpus");
    std::string result;
    std::array<char, kReadChunkBytes> chunk{};
    while (file) {
        file.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = file.gcount();
        if (count < 0) throw std::runtime_error("failed reading Go parity corpus");
        const auto size = static_cast<std::size_t>(count);
        if (size > kMaxCorpusBytes - result.size()) {
            throw std::runtime_error("Go parity corpus exceeds byte bound");
        }
        result.append(chunk.data(), size);
    }
    if (!file.eof() || result.empty()) throw std::runtime_error("failed reading Go parity corpus");
    return result;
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

bool stateOnlyCase(std::string_view name) {
    static const std::set<std::string> names{
        "replayed-graph", "lower-ordinal-at-newer-version",
        "changed-channel-at-same-ordinal", "same-ordinal-freshness-renewal",
        "forward-promotion", "repeat-exact-artifact"};
    return names.contains(std::string(name));
}

struct NativeResult {
    std::string stage = "metadata";
    std::string error;
    int targetRequests = 0;
    Json verified = nullptr;
};

NativeResult runVectorMetadataOnly(const Json& input) {
    NativeResult result;
    try {
        MetadataIdentity enrolled = MetadataIdentity::fromJson(input.at("state").at("root"));
        const auto previousRoot = input.find("rootBefore");
        if (previousRoot != input.end() && !previousRoot->is_null()
            && previousRoot->is_string() && !previousRoot->get_ref<const std::string&>().empty()) {
            const auto rotation = motchi::native_tuf::rotateMetadata(input, enrolled);
            if (rotation.previousRoot.toJson() != enrolled.toJson()) {
                throw std::runtime_error("rotation result did not preserve its enrolled identity");
            }
            enrolled = rotation.nextRoot;
        }
        const auto now = motchi::native_tuf::parseEffectiveTime(input.at("now"));
        const auto verified = motchi::native_tuf::verifyMetadata(input, enrolled, now);
        result.verified = verified.goJson;
        result.targetRequests = 1;
        const std::string observedPath = input.at("observedPath").get<std::string>();
        const auto payload = decodeBase64Payload(input.at("payload"));
        motchi::native_tuf::verifyBytes(observedPath, payload, verified);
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
    if (stateOnlyCase(name)) return;
    const Json& input = vector.at("input");
    const NativeResult actual = runVectorMetadataOnly(input);

    // Compare the oracle only after verification; it never supplies verification inputs.
    const Json& expected = vector.at("expected");
    const std::string expectedStage = expected.at("stage").get<std::string>();
    const std::string expectedError = expected.at("error").get<std::string>();
    const int expectedRequests = expected.at("targetRequests").get<int>();
    const Json expectedVerified = expected.at("verified");
    if (actual.stage != expectedStage || actual.error != expectedError
        || actual.targetRequests != expectedRequests || actual.verified != expectedVerified) {
        throw std::runtime_error(name + ": Go/native mismatch; Go expected "
            + expectedStage + "/" + expectedError + ", native observed "
            + actual.stage + "/" + actual.error);
    }
    if (actual.stage == "accepted") ++accepted;
    if (actual.stage == "payload") ++payloadChecks;
    ++compared;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || sodium_init() < 0
        || std::string_view(sodium_version_string()) != "1.0.22") {
        std::cerr << "usage: native_tuf_profile_test <Go parity corpus>; expected libsodium 1.0.22\n";
        return 2;
    }
    try {
        motchi::native_tuf::verifyParserBounds();
        const std::string raw = readBoundedFile(argv[1]);
        const Json vectors = Json::parse(raw);
        if (!vectors.is_array() || vectors.size() != 31U) {
            throw std::runtime_error("Go parity corpus case count changed");
        }
        std::size_t compared = 0;
        std::size_t accepted = 0;
        std::size_t payloadChecks = 0;
        for (const Json& vector : vectors) compareVector(vector, compared, accepted, payloadChecks);
        if (compared != 25U || accepted != 3U || payloadChecks != 3U) {
            throw std::runtime_error("metadata-only differential inventory changed");
        }
        std::cout << "PASS: " << compared << " metadata/payload/root-rotation vectors match the Go oracle\n";
        std::cout << "PASS: " << accepted << " accepted metadata graphs return exact Go Verified JSON\n";
        std::cout << "PASS: " << payloadChecks << " payload failures reject exact path/hash/length substitutions\n";
        std::cout << "PASS: bounded JSON depth, duplicate-member, metadata-size, and corpus-read checks\n";
        std::cout << "NOT_RUN: state, clock, and durable role/promotion floor decisions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
