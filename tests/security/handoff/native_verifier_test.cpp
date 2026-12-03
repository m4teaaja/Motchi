#include "synthetic_verifier.hpp"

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
    ok = ok && !verifySyntheticTarget(json, changed, fixture.publicKey);
    auto wrongKey = fixture.publicKey;
    wrongKey[0] ^= 0x80;
    ok = ok && !verifySyntheticTarget(json, fixture.payload, wrongKey);
    auto wrongLength = descriptor;
    wrongLength["target"]["length"] = fixture.payload.size() + 1;
    ok = ok && !verifySyntheticTarget(wrongLength.dump(), fixture.payload, fixture.publicKey);
    auto wrongSchema = descriptor;
    wrongSchema["schema"] = "other";
    ok = ok && !verifySyntheticTarget(wrongSchema.dump(), fixture.payload, fixture.publicKey);
    ok = ok && !verifySyntheticTarget("{", fixture.payload, fixture.publicKey);
    return ok;
}
} // namespace

int main() {
    if (!run()) {
        std::cerr << "native handoff verifier positive/rejection assertions failed\n";
        return 1;
    }
    std::cout << "native handoff verifier: 1 positive, 5 rejection assertions passed\n";
    return 0;
}
