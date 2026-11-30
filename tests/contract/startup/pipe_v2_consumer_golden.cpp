#include "motchi/startup_pipe_v2.h"
#include "motchi/startup_v2.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>

namespace {

template <typename UInt>
UInt little_endian(const std::uint8_t* data) {
    static_assert(sizeof(UInt) <= sizeof(std::uint64_t));
    std::uint64_t value = 0;
    for (std::size_t index = 0; index != sizeof(UInt); ++index) {
        value |= static_cast<std::uint64_t>(data[index]) << (index * 8U);
    }
    return static_cast<UInt>(value);
}

struct Frame {
    std::array<std::uint8_t, MOTCHI_SP_V2_HEADER_SIZE> header{};
    std::array<std::uint8_t, MOTCHI_SP_V2_MAX_PAYLOAD> payload{};
};

enum class ReadResult { ok, version, malformed };

ReadResult read(std::istream& input, Frame& frame, std::uint16_t type,
                std::uint32_t sequence, std::uint32_t generation, std::size_t size) {
    if (!input.read(reinterpret_cast<char*>(frame.header.data()), static_cast<std::streamsize>(frame.header.size()))) {
        return ReadResult::malformed;
    }
    const auto* header = frame.header.data();
    const std::array<std::uint8_t, 4> magic{'M', 'T', 'S', 'P'};
    for (std::size_t index = 0; index != magic.size(); ++index) {
        if (header[index] != magic[index]) {
            return ReadResult::malformed;
        }
    }
    if (header[MOTCHI_SP_V2_OFFSET_MAJOR] != MOTCHI_SP_V2_MAJOR) {
        return ReadResult::version;
    }
    if (header[MOTCHI_SP_V2_OFFSET_MINOR] != MOTCHI_SP_V2_MINOR ||
        little_endian<std::uint16_t>(header + MOTCHI_SP_V2_OFFSET_TYPE) != type ||
        little_endian<std::uint32_t>(header + MOTCHI_SP_V2_OFFSET_FLAGS) != 0 ||
        little_endian<std::uint32_t>(header + MOTCHI_SP_V2_OFFSET_SEQUENCE) != sequence ||
        little_endian<std::uint32_t>(header + MOTCHI_SP_V2_OFFSET_GENERATION) != generation ||
        little_endian<std::uint32_t>(header + MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH) != size ||
        size > frame.payload.size()) {
        return ReadResult::malformed;
    }
    return input.read(reinterpret_cast<char*>(frame.payload.data()), static_cast<std::streamsize>(size))
               ? ReadResult::ok
               : ReadResult::malformed;
}

bool consumer_session(std::istream& input) {
    Frame frame{};
    if (read(input, frame, MOTCHI_SP_V2_HELLO_ACK, 1, 0, MOTCHI_SP_V2_PAYLOAD_HELLO_ACK) != ReadResult::ok ||
        little_endian<std::uint64_t>(frame.payload.data()) != 0 ||
        read(input, frame, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, 5) != ReadResult::ok) {
        return false;
    }
    const auto* p = frame.payload.data();
    if (p[0] != MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED || p[1] != 3 ||
        p[2] != MOTCHI_STARTUP_V2_CHANNEL_STABLE || p[3] != MOTCHI_STARTUP_V2_CHANNEL_BETA ||
        p[4] != MOTCHI_STARTUP_V2_CHANNEL_DEV) {
        return false;
    }

    constexpr std::uint32_t selection_generation = 2;
    for (std::uint32_t stage = MOTCHI_STARTUP_V2_STATE_VERIFY_METADATA;
         stage <= MOTCHI_STARTUP_V2_STATE_VERIFY_ARTIFACT; ++stage) {
        if (read(input, frame, MOTCHI_SP_V2_STATE, stage - 1, selection_generation,
                 MOTCHI_SP_V2_PAYLOAD_STATE) != ReadResult::ok ||
            little_endian<std::uint32_t>(p) != stage) {
            return false;
        }
    }
    if (read(input, frame, MOTCHI_SP_V2_ARTIFACT_READY, 6, selection_generation,
             MOTCHI_SP_V2_PAYLOAD_ARTIFACT_READY) != ReadResult::ok ||
        little_endian<std::uint32_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_PROFILE) !=
            MOTCHI_STARTUP_V2_PROFILE_STANDALONE_DEV ||
        p[MOTCHI_SP_V2_OFFER_OFFSET_CHANNEL] != MOTCHI_STARTUP_V2_CHANNEL_BETA ||
        little_endian<std::uint64_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_SIZE) != 200 ||
        little_endian<std::uint32_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_TTL_MS) != 5000 ||
        little_endian<std::uint64_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_SIGNED_EXPIRY_UNIX_MS) != 1796070000000ULL ||
        little_endian<std::uint64_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_SIGNED_DEADLINE_MS) != 5100 ||
        little_endian<std::uint64_t>(p + MOTCHI_SP_V2_OFFER_OFFSET_PUBLISHED_MS) != 100) {
        return false;
    }
    for (std::size_t index = 0; index != MOTCHI_STARTUP_V2_SHA256_BYTES; ++index) {
        if (p[MOTCHI_SP_V2_OFFER_OFFSET_SHA256 + index] != 0x23) {
            return false;
        }
    }
    std::array<std::uint8_t, MOTCHI_STARTUP_V2_NONCE_BYTES> nonce{};
    for (std::size_t index = 0; index != nonce.size(); ++index) {
        nonce[index] = p[MOTCHI_SP_V2_OFFER_OFFSET_NONCE + index];
        if (nonce[index] != 0x45) {
            return false;
        }
    }

    // The offer and ACK are separate frames. A controller stays pending in between.
    if (read(input, frame, MOTCHI_SP_V2_READY_CONSUMED, 7, selection_generation,
             MOTCHI_SP_V2_PAYLOAD_READY_CONSUMED) != ReadResult::ok) {
        return false;
    }
    for (std::size_t index = 0; index != nonce.size(); ++index) {
        if (p[index] != nonce[index]) {
            return false;
        }
    }
    return input.peek() == std::char_traits<char>::eof();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        return 1;
    }
    std::ifstream positive(argv[1], std::ios::binary);
    if (!consumer_session(positive)) {
        std::cerr << "V2 native consumer golden changed\n";
        return 1;
    }
    std::ifstream mixed(argv[2], std::ios::binary);
    Frame rejected{};
    if (read(mixed, rejected, MOTCHI_SP_V2_HELLO_ACK, 1, 0, MOTCHI_SP_V2_PAYLOAD_HELLO_ACK) != ReadResult::version ||
        mixed.tellg() != std::streampos(MOTCHI_SP_V2_HEADER_SIZE)) {
        std::cerr << "native consumer read a mixed-major payload or failed to reject its header\n";
        return 1;
    }
    return 0;
}
