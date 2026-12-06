#include "verifier.hpp"

#include <sodium.h>

#include <array>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    if (argc != 2 || _setmode(_fileno(stdin), _O_BINARY) == -1) return 2;
    const std::string_view mode = argv[1];
    if (mode != "--bounded" && mode != "--aggregate") return 2;

    constexpr std::size_t maxRequest = 16U * 1024U * 1024U;
    std::array<char, 64U * 1024U> chunk{};
    std::string input;
    while (std::cin.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) || std::cin.gcount() != 0) {
        const auto count = static_cast<std::size_t>(std::cin.gcount());
        if (count > maxRequest - input.size()) return 1;
        input.append(chunk.data(), count);
    }
    if (!std::cin.eof() || input.empty()) return 1;

    if (mode == "--aggregate" && (sodium_init() < 0 || std::string_view(sodium_version_string()) != "1.0.22")) return 2;

    const auto result = mode == "--bounded"
        ? motchi::native_tuf::verifyBounded(input).toJson()
        : motchi::native_tuf::measureAggregateWork(motchi::native_tuf::Json::parse(input), input.size());
    std::cout << result.dump() << '\n';
    return std::cout ? 0 : 1;
}
