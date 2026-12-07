#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace motchi::http_v2_proof_qa {

struct Fields {
    std::string issuer;
    std::string audience;
    std::string operation;
    std::array<unsigned char, 16> challenge_id{};
    std::array<unsigned char, 32> nonce{};
    std::array<unsigned char, 32> state{};
    std::string expiry_text;
    std::array<unsigned char, 32> public_key{};
    std::array<unsigned char, 32> context_hash{};
};

// Test-only implementation of the frozen HTTP V2 proof transcript.
bool build_transcript(const Fields& fields, std::vector<unsigned char>& output);

// Strict canonical unpadded base64url decode with an exact decoded length.
bool decode_base64url_exact(const std::string& encoded, std::size_t expected,
                            std::vector<unsigned char>& output);

// Match the existing Go proofContext derivation for Discord and refresh.
bool derive_operation_context(const std::string& operation, const std::string& verifier,
                              const std::string& predecessor,
                              std::array<unsigned char, 32>& output);

std::string lowercase_hex(const std::vector<unsigned char>& bytes);

} // namespace motchi::http_v2_proof_qa
