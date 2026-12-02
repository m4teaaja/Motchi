#include <sodium.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

bool decode(std::string_view hex, std::vector<unsigned char>& output) {
    if (hex == "-") {
        output.clear();
        return true;
    }
    output.resize(hex.size() / 2);
    return sodium_hex2bin(output.data(), output.size(), hex.data(),
                          hex.size(), nullptr, nullptr, nullptr) == 0;
}

bool admits_signature(std::span<const unsigned char> signature) {
    if (signature.size() != crypto_sign_ed25519_BYTES
        || crypto_core_ed25519_is_valid_point(signature.data()) != 1) {
        return false;
    }
    const auto scalar = signature.last<crypto_core_ed25519_SCALARBYTES>();
    std::array<unsigned char, crypto_core_ed25519_NONREDUCEDSCALARBYTES> wide{};
    std::array<unsigned char, crypto_core_ed25519_SCALARBYTES> reduced{};
    std::ranges::copy(scalar, wide.begin());
    crypto_core_ed25519_scalar_reduce(reduced.data(), wide.data());
    return std::ranges::equal(scalar, reduced);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3 || sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22") {
        return 2;
    }
    std::ifstream input(argv[1]);
    std::ofstream output(argv[2], std::ios::binary);
    if (!input || !output) {
        return 3;
    }
    std::string name, key_hex, signature_hex, message_hex, key_expected, verify_expected;
    std::vector<unsigned char> key, signature, message;
    while (input >> name) {
        if (!(input >> key_hex >> signature_hex >> message_hex >> key_expected >> verify_expected)
            || !decode(key_hex, key) || !decode(signature_hex, signature)
            || !decode(message_hex, message)) {
            return 4;
        }
        const unsigned char empty = 0;
        const bool key_ok = key.size() == crypto_sign_ed25519_PUBLICKEYBYTES
            && crypto_core_ed25519_is_valid_point(key.data()) == 1;
        const bool verified = key_ok && admits_signature(signature)
            && crypto_sign_ed25519_verify_detached(
                signature.data(), message.empty() ? &empty : message.data(),
                static_cast<unsigned long long>(message.size()), key.data()) == 0;
        output << name << ' ' << key_ok << ' ' << verified << '\n';
    }
    return input.eof() && output.flush() ? 0 : 5;
}
