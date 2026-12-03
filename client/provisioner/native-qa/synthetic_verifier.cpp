#include "synthetic_verifier.hpp"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <array>
#include <string>
#include <vector>

namespace motchi::provisioner::qa {
namespace {
using Json = nlohmann::json;

std::string targetStatement(const std::string& digest, std::size_t length) {
    return "motchi-native-qa-target-v1\n" + digest + "\n" + std::to_string(length) + "\n";
}

bool decodeSignature(const std::string& encoded,
    std::array<std::uint8_t, crypto_sign_BYTES>& signature) {
    std::size_t decoded = 0;
    if (sodium_base642bin(signature.data(), signature.size(), encoded.data(), encoded.size(),
            nullptr, &decoded, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0
        || decoded != signature.size()) {
        return false;
    }
    std::array<char, crypto_sign_BYTES * 2> canonical{};
    sodium_bin2base64(canonical.data(), canonical.size(), signature.data(), signature.size(),
        sodium_base64_VARIANT_ORIGINAL);
    return encoded == canonical.data();
}
} // namespace

bool verifySyntheticTarget(std::string_view descriptor,
    std::span<const std::uint8_t> payload,
    const std::array<std::uint8_t, 32>& publicKey) noexcept {
    try {
        if (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22") return false;
        const Json value = Json::parse(descriptor);
        if (!value.is_object() || value.size() != 3
            || value.value("schema", std::string{}) != "motchi-native-qa-target-v1"
            || !value.contains("target") || !value.at("target").is_object()
            || !value.contains("signature") || !value.at("signature").is_object()) return false;
        const Json& target = value.at("target");
        const Json& signedBy = value.at("signature");
        if (target.size() != 2 || signedBy.size() != 2
            || !target.contains("sha256") || !target.at("sha256").is_string()
            || !target.contains("length") || !target.at("length").is_number_unsigned()
            || !signedBy.contains("method") || signedBy.at("method") != "ed25519"
            || !signedBy.contains("value") || !signedBy.at("value").is_string()) return false;

        std::array<std::uint8_t, crypto_hash_sha256_BYTES> digest{};
        if (crypto_hash_sha256(digest.data(), payload.data(), payload.size()) != 0) return false;
        std::array<char, crypto_hash_sha256_BYTES * 2 + 1> digestText{};
        sodium_bin2hex(digestText.data(), digestText.size(), digest.data(), digest.size());
        const std::string digestHex(digestText.data());
        if (target.at("length").get<std::uint64_t>() != payload.size()
            || target.at("sha256").get<std::string>() != digestHex) return false;

        std::array<std::uint8_t, crypto_sign_BYTES> signature{};
        if (!decodeSignature(signedBy.at("value").get<std::string>(), signature)) return false;
        const std::string statement = targetStatement(digestHex, payload.size());
        return crypto_sign_verify_detached(signature.data(),
            reinterpret_cast<const unsigned char*>(statement.data()), statement.size(), publicKey.data()) == 0;
    } catch (...) {
        return false;
    }
}

} // namespace motchi::provisioner::qa
