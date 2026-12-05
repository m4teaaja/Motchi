#include "verifier.hpp"

#include <array>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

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
    const std::string_view mode = argc > 1 ? argv[1] : std::string_view{};
    if (mode == "--role-work" && argc == 2) {
        motchi::native_tuf::runVerifierSelfChecks();
        motchi::native_tuf::measureRoleWork(std::cout);
        return 0;
    }
    if (mode == "--parity-stdin" && argc == 2) {
        std::string input;
        if (!readBounded(std::cin, input)) return 1;
        motchi::native_tuf::runVerifierSelfChecks();
        const auto result = motchi::native_tuf::verifyBounded(input);
        if (result.stage == motchi::native_tuf::VerifyStage::input
            && result.error == motchi::native_tuf::VerifyError::metadata) return 1;
        std::cout << result.toJson().dump() << '\n';
        return 0;
    }
    if (mode == "--aggregate-work" && argc == 2) {
        std::string input;
        if (!readBounded(std::cin, input)) return 1;
        if (input.find('\0') != std::string::npos) return 1;
        motchi::native_tuf::runVerifierSelfChecks();
        try {
            const auto parsed = motchi::native_tuf::Json::parse(input);
            std::cout << motchi::native_tuf::measureAggregateWork(parsed, input.size()).dump() << '\n';
            return 0;
        } catch (const std::exception&) {
            return 1;
        }
    }
    if ((mode == "--parity-file" || mode == "--parity-corpus") && argc == 3) {
        std::ifstream file(argv[2], std::ios::binary);
        std::string corpus;
        if (!file || !readBounded(file, corpus)) return 1;
        if (corpus.find('\0') != std::string::npos) return 1;
        motchi::native_tuf::runVerifierSelfChecks();
        try {
            const auto vectors = motchi::native_tuf::Json::parse(corpus);
            if (!vectors.is_array()) return 1;
            motchi::native_tuf::Json results = motchi::native_tuf::Json::array();
            for (const auto& vector : vectors) {
                if (!vector.is_object() || !vector.contains("input")) return 1;
                const std::string request = vector.at("input").dump();
                results.push_back(motchi::native_tuf::verifyBounded(request).toJson());
            }
            std::cout << results.dump() << '\n';
            return 0;
        } catch (const std::exception&) {
            return 1;
        }
    }
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        std::string corpus;
        if (!file || !readBounded(file, corpus) || corpus.find('\0') != std::string::npos) return 1;
        motchi::native_tuf::runVerifierSelfChecks();
        try {
            const auto vectors = motchi::native_tuf::Json::parse(corpus);
            if (!vectors.is_array() || vectors.empty()) return 1;
            for (const auto& vector : vectors) {
                if (!vector.is_object() || !vector.contains("input") || !vector.contains("expected")
                    || !vector.at("expected").is_object()) return 1;
                const auto actual = motchi::native_tuf::verifyBounded(vector.at("input").dump()).toJson();
                const auto& expected = vector.at("expected");
                const std::string expectedStage = expected.at("stage").get<std::string>();
                const std::string expectedError = expected.at("error").get<std::string>();
                if (actual.at("stage") != expectedStage || actual.at("error") != expectedError
                    || actual.at("targetRequests") != expected.at("targetRequests")
                    || actual.at("verified") != expected.at("verified")
                    || actual.at("state") != expected.at("state")) {
                    const std::string name = vector.value("name", "unnamed vector");
                    std::cerr << "FAIL: " << name << ": Go/native mismatch; Go expected "
                        << expectedStage << '/' << expectedError << ", native observed "
                        << actual.at("stage").get<std::string>() << '/'
                        << actual.at("error").get<std::string>()
                        << " (state/target request/verified mismatch)\n";
                    return 1;
                }
            }
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "FAIL: " << error.what() << '\n';
            return 1;
        }
    }
    return 2;
}
