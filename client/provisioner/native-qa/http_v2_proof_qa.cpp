#include "http_v2_proof_qa.hpp"

#include <sodium.h>

#include <algorithm>
#include <limits>

namespace motchi::http_v2_proof_qa {
namespace {

bool append_field(std::vector<unsigned char>& transcript, const unsigned char* data,
                  std::size_t length) {
    if (length > std::numeric_limits<std::uint16_t>::max()) return false;
    const auto size = static_cast<std::uint16_t>(length);
    transcript.push_back(static_cast<unsigned char>(size >> 8));
    transcript.push_back(static_cast<unsigned char>(size));
    transcript.insert(transcript.end(), data, data + length);
    return true;
}

bool append_text(std::vector<unsigned char>& transcript, const std::string& text) {
    if (!std::all_of(text.begin(), text.end(), [](unsigned char ch) { return ch <= 0x7f; })) return false;
    return append_field(transcript, reinterpret_cast<const unsigned char*>(text.data()), text.size());
}

template <std::size_t N>
bool append_array(std::vector<unsigned char>& transcript, const std::array<unsigned char, N>& bytes) {
    return append_field(transcript, bytes.data(), bytes.size());
}

} // namespace

bool build_transcript(const Fields& fields, std::vector<unsigned char>& output) {
    output.clear();
    output.reserve(256);
    return append_text(output, "MOTCHI-DEVICE-PROOF-V2")
        && append_text(output, fields.issuer)
        && append_text(output, fields.audience)
        && append_text(output, fields.operation)
        && append_array(output, fields.challenge_id)
        && append_array(output, fields.nonce)
        && append_array(output, fields.state)
        && append_text(output, fields.expiry_text)
        && append_array(output, fields.public_key)
        && append_array(output, fields.context_hash);
}

bool decode_base64url_exact(const std::string& encoded, std::size_t expected,
                            std::vector<unsigned char>& output) {
    output.clear();
    if (expected > std::numeric_limits<std::size_t>::max() - 2) return false;
    output.resize(expected + 2);
    std::size_t decoded = 0;
    if (sodium_base642bin(output.data(), output.size(), encoded.data(), encoded.size(), nullptr,
                          &decoded, nullptr, sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0
        || decoded != expected) {
        sodium_memzero(output.data(), output.size());
        output.clear();
        return false;
    }
    std::vector<char> canonical(sodium_base64_ENCODED_LEN(expected,
        sodium_base64_VARIANT_URLSAFE_NO_PADDING));
    sodium_bin2base64(canonical.data(), canonical.size(), output.data(), decoded,
                      sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    if (encoded.size() != std::char_traits<char>::length(canonical.data())
        || !std::equal(encoded.begin(), encoded.end(), canonical.begin())) {
        sodium_memzero(output.data(), output.size());
        output.clear();
        return false;
    }
    output.resize(expected);
    return true;
}

bool derive_operation_context(const std::string& operation, const std::string& verifier,
                              const std::string& predecessor,
                              std::array<unsigned char, 32>& output) {
    output.fill(0);
    if (operation == "discord") {
        return crypto_hash_sha256(output.data(),
            reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size()) == 0;
    }
    if (operation != "refresh") return false;
    std::vector<unsigned char> decoded;
    if (!decode_base64url_exact(predecessor, 32, decoded)) return false;
    const auto status = crypto_hash_sha256(output.data(), decoded.data(), decoded.size());
    sodium_memzero(decoded.data(), decoded.size());
    if (status != 0) output.fill(0);
    return status == 0;
}

std::string lowercase_hex(const std::vector<unsigned char>& bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(bytes.size() * 2, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[bytes[i] >> 4];
        result[i * 2 + 1] = digits[bytes[i] & 0x0f];
    }
    return result;
}

} // namespace motchi::http_v2_proof_qa
