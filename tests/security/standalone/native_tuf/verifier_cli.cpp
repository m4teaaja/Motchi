#include "verifier.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

constexpr std::size_t kMaxRequestBytes = 16U * 1024U * 1024U;
constexpr std::size_t kReadChunkBytes = 64U * 1024U;

bool readBounded(std::istream& stream, std::string& value) {
    std::array<char, kReadChunkBytes> chunk{};
    while (stream) {
        stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = stream.gcount();
        if (count < 0 || static_cast<std::size_t>(count) > kMaxRequestBytes - value.size()) return false;
        value.append(chunk.data(), static_cast<std::size_t>(count));
    }
    return stream.eof() && !value.empty();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || std::string_view(argv[1]) != "--parity-stdin") {
        return 2;
    }
    std::string input;
    if (!readBounded(std::cin, input)) return 1;
    motchi::native_tuf::runVerifierSelfChecks();
    const auto result = motchi::native_tuf::verifyBounded(input);
    std::cout << result.toJson().dump() << '\n';
    return 0;
}
