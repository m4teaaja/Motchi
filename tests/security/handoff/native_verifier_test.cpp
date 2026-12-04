#include "../../../client/provisioner/native-qa/synthetic_verifier.hpp"

#include <sodium.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>

namespace {
using Byte = std::uint8_t;
using Json = nlohmann::json;

struct Fixture {
    std::array<Byte, crypto_sign_PUBLICKEYBYTES> publicKey{};
    std::array<Byte, crypto_sign_SECRETKEYBYTES> secretKey{};
    std::vector<Byte> payload{'o','w','n','e','d',' ','s','y','n','t','h','e','t','i','c',' ','b','y','t','e','s'};
    ~Fixture() { sodium_memzero(secretKey.data(), secretKey.size()); }

    Json descriptor() const {
        std::array<Byte, crypto_hash_sha256_BYTES> digest{};
        if (crypto_hash_sha256(digest.data(), payload.data(), payload.size()) != 0)
            throw std::runtime_error("test digest failed");
        std::array<char, crypto_hash_sha256_BYTES * 2 + 1> hex{};
        sodium_bin2hex(hex.data(), hex.size(), digest.data(), digest.size());
        const std::string statement = std::string("motchi-native-qa-target-v1\n")
            + hex.data() + "\n" + std::to_string(payload.size()) + "\n";
        std::array<Byte, crypto_sign_BYTES> signature{};
        unsigned long long length = 0;
        if (crypto_sign_detached(signature.data(), &length,
                reinterpret_cast<const Byte*>(statement.data()), statement.size(), secretKey.data()) != 0
            || length != signature.size()) throw std::runtime_error("test signature failed");
        std::array<char, crypto_sign_BYTES * 2> encoded{};
        sodium_bin2base64(encoded.data(), encoded.size(), signature.data(), signature.size(),
            sodium_base64_VARIANT_ORIGINAL);
        return Json{{"schema","motchi-native-qa-target-v1"},
            {"target",{{"sha256",hex.data()},{"length",payload.size()}}},
            {"signature",{{"method","ed25519"},{"value",encoded.data()}}}};
    }
};

bool run() {
    constexpr std::array<Byte, crypto_sign_SEEDBYTES> seed{
        0x6d,0x6f,0x74,0x63,0x68,0x69,0x2d,0x68,0x61,0x6e,0x64,0x6f,0x66,0x66,0x2d,0x71,
        0x61,0x2d,0x6f,0x6e,0x6c,0x79,0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08};
    Fixture fixture;
    if (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22"
        || crypto_sign_seed_keypair(fixture.publicKey.data(), fixture.secretKey.data(), seed.data()) != 0)
        return false;
    const Json descriptor = fixture.descriptor();
    const auto json = descriptor.dump();
    using motchi::provisioner::qa::verifySyntheticTarget;
    bool ok = verifySyntheticTarget(json, fixture.payload, fixture.publicKey);
    auto changed = fixture.payload;
    changed.front() ^= 0x01;
    ok &= !verifySyntheticTarget(json, changed, fixture.publicKey);
    auto wrongKey = fixture.publicKey;
    wrongKey[0] ^= 0x80;
    ok &= !verifySyntheticTarget(json, fixture.payload, wrongKey);
    auto wrongLength = descriptor;
    wrongLength["target"]["length"] = fixture.payload.size() + 1;
    const bool lengthMismatchRejected = !verifySyntheticTarget(wrongLength.dump(), fixture.payload, fixture.publicKey);
    ok &= lengthMismatchRejected;
    auto wrongSchema = descriptor;
    wrongSchema["schema"] = "other";
    ok &= !verifySyntheticTarget(wrongSchema.dump(), fixture.payload, fixture.publicKey);
    const bool malformedJsonRejected = !verifySyntheticTarget("{", fixture.payload, fixture.publicKey);
    ok &= malformedJsonRejected;
    std::string duplicateTop = json;
    duplicateTop.insert(duplicateTop.find("\"schema\":"), "\"schema\":\"other\",");
    ok &= !verifySyntheticTarget(duplicateTop, fixture.payload, fixture.publicKey);
    std::string duplicateNested = json;
    duplicateNested.insert(duplicateNested.find("\"sha256\":"), "\"sha256\":\"bad\",");
    ok &= !verifySyntheticTarget(duplicateNested, fixture.payload, fixture.publicKey);
    // Both schema values match. A DOM parser that normalizes duplicate keys would
    // otherwise accept the original three-member signed descriptor.
    const std::string duplicateSeparated = "{\"schema\":" + descriptor.at("schema").dump()
        + ",\"signature\":" + descriptor.at("signature").dump()
        + ",\"schema\":" + descriptor.at("schema").dump()
        + ",\"target\":" + descriptor.at("target").dump() + "}";
    ok &= !verifySyntheticTarget(duplicateSeparated, fixture.payload, fixture.publicKey);
    const std::string embeddedNul = json + std::string("\0", 1);
    ok &= !verifySyntheticTarget(embeddedNul, fixture.payload, fixture.publicKey);
    const std::string oversizedDescriptor(16 * 1024 + 1 - json.size(), ' ');
    const std::string validButOversizedDescriptor = oversizedDescriptor + json;
    const bool validOversizedDescriptorRejected = validButOversizedDescriptor.size() > 16 * 1024
        && Json::accept(validButOversizedDescriptor)
        && !verifySyntheticTarget(validButOversizedDescriptor, fixture.payload, fixture.publicKey);
    ok &= validOversizedDescriptorRejected;
    const std::string deepDescriptor = std::string(8190, '[') + "null" + std::string(8190, ']');
    std::size_t parsedEvents = 0;
    const bool deepRejected = !verifySyntheticTarget(deepDescriptor, fixture.payload,
        fixture.publicKey, &parsedEvents);
    ok &= deepDescriptor.size() <= 16 * 1024 && deepRejected
        && parsedEvents > 0 && parsedEvents < 100;
    auto overLimitLength = descriptor;
    overLimitLength["target"]["length"] = 64ULL * 1024 * 1024 + 1;
    const bool declaredPayloadLimitRejected = !verifySyntheticTarget(overLimitLength.dump(), fixture.payload, fixture.publicKey);
    ok &= declaredPayloadLimitRejected;
    Fixture oversizedPayloadFixture;
    oversizedPayloadFixture.publicKey = fixture.publicKey;
    oversizedPayloadFixture.secretKey = fixture.secretKey;
    oversizedPayloadFixture.payload.resize(64ULL * 1024 * 1024 + 1);
    const Json oversizedPayloadDescriptor = oversizedPayloadFixture.descriptor();
    const bool matchingOversizedPayloadRejected = oversizedPayloadDescriptor.at("target").at("length").get<std::uint64_t>()
            == oversizedPayloadFixture.payload.size()
        && oversizedPayloadDescriptor.at("target").at("sha256")
            != descriptor.at("target").at("sha256")
        && !verifySyntheticTarget(oversizedPayloadDescriptor.dump(), oversizedPayloadFixture.payload, fixture.publicKey);
    ok &= matchingOversizedPayloadRejected;
    if (!lengthMismatchRejected) std::cerr << "length mismatch case was not rejected by verifier\n";
    if (!malformedJsonRejected) std::cerr << "malformed JSON case was not rejected by parser\n";
    if (!validOversizedDescriptorRejected) std::cerr << "valid oversized descriptor was not rejected at descriptor cap\n";
    if (!declaredPayloadLimitRejected) std::cerr << "declared payload size over cap was not rejected\n";
    if (!matchingOversizedPayloadRejected) std::cerr << "matching oversized payload was not rejected at payload cap\n";
    return ok;
}
} // namespace

int main() {
    if (!run()) {
        std::cerr << "native handoff verifier positive/rejection assertions failed\n";
        return 1;
    }
    std::cout << "native handoff verifier: 1 positive, 13 rejection assertions passed\n";
    return 0;
}
