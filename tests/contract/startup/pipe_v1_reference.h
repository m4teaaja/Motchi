// Test-only C++ reference codec for the startup pipe binding V1 (contracts/startup/PIPE_V1.md). Mirrors
// tests/contract/startup/pipev1 (Go) so the golden corpus is pinned from both languages. Production codecs
// belong to S06 (provider) and S08 (controller); this file is never linked into a shipping target.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace motchi::contract::pipe {

enum class Direction { ControllerToProvider, ProviderToController };

struct Frame {
    uint16_t type = 0;
    uint8_t minor = 0;
    uint32_t sequence = 0;
    uint32_t generation = 0;

    uint32_t capabilities = 0;
    uint8_t selectedMinor = 0;
    std::string username;
    std::vector<uint8_t> password;
    uint8_t channel = 0;
    uint8_t outcome = 0;
    uint8_t state = 0;
    std::vector<uint8_t> channels;
    uint8_t stage = 0;
    uint64_t done = 0, total = 0;
    uint16_t code = 0;
    uint8_t retryable = 0;
    std::array<uint8_t, 16> correlation{};
    uint32_t profile = 0;
    uint64_t size = 0;
    std::array<uint8_t, 32> sha256{};
    std::array<uint8_t, 16> nonce{};
    uint32_t validForMs = 0;
};

struct DecodeResult {
    bool ok = false;
    std::string error;  // stable name when !ok
    Frame frame;
    size_t consumed = 0;
};

DecodeResult decode(std::span<const uint8_t> buf, Direction dir, bool single);
std::vector<uint8_t> encode(const Frame& f);
std::string render(const Frame& f);
std::string renderResult(const DecodeResult& r);

// Runs a controller session scenario; returns false and sets `error` for a malformed script.
bool runScript(std::string_view script, std::span<const uint8_t> stream, std::string& transcript, std::string& error);

}  // namespace motchi::contract::pipe
