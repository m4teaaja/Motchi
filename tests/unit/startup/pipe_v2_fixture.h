#pragma once

#include "motchi/startup/pipe_v2_reader.h"

#include <algorithm>

namespace startup_test {

using namespace motchi::startup;

inline PipeV2Reader::Result readFrame(PipeV2Reader& reader, uint16_t type, uint32_t sequence,
                                     uint32_t generation, std::span<const uint8_t> payload = {}) {
    std::array<uint8_t, MOTCHI_SP_V2_HEADER_SIZE> header{'M', 'T', 'S', 'P', MOTCHI_SP_V2_MAJOR};
    auto put = [&](size_t offset, size_t width, uint32_t value) {
        for (size_t i = 0; i < width; ++i) header[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    put(MOTCHI_SP_V2_OFFSET_TYPE, 2, type);
    put(MOTCHI_SP_V2_OFFSET_SEQUENCE, 4, sequence);
    put(MOTCHI_SP_V2_OFFSET_GENERATION, 4, generation);
    put(MOTCHI_SP_V2_OFFSET_PAYLOAD_LENGTH, 4, static_cast<uint32_t>(payload.size()));
    struct Input { std::span<const uint8_t> header; std::span<const uint8_t> payload; };
    Input input{header, payload};
    return reader.read([](void* context, std::span<uint8_t> out) noexcept {
        auto& input = *static_cast<Input*>(context);
        const auto data = input.header.empty() ? input.payload : input.header;
        input.header = {};
        if (data.size() != out.size()) return false;
        std::copy(data.begin(), data.end(), out.begin());
        return true;
    }, &input);
}

inline bool acceptWrite(void*, uint16_t, uint32_t, const HandoffNonce&) noexcept { return true; }

inline bool postV2Cancelled(StartupController& controller, StartupEventQueue& queue, MonotonicClock clock,
                            bool provisioning = false) {
    constexpr std::array<uint8_t, MOTCHI_SP_V2_PAYLOAD_HELLO_ACK> hello{};
    constexpr std::array<uint8_t, 3> grants{MOTCHI_STARTUP_V2_RESULT_BROWSER_FLOW_COMPLETED, 1,
                                            MOTCHI_STARTUP_V2_CHANNEL_STABLE};
    PipeV2Reader reader(controller.pipePairId(), clock);
    const auto generation = controller.generation();
    const auto first = generation - (provisioning ? 1 : 0);
    if (readFrame(reader, MOTCHI_SP_V2_HELLO_ACK, 1, 0, hello) != PipeV2Reader::Result::Frame ||
        reader.beginOperation(first) != 1) return false;
    if (provisioning &&
        (readFrame(reader, MOTCHI_SP_V2_DEVICE_ENTITLEMENTS, 2, 1, grants) != PipeV2Reader::Result::Frame ||
         reader.beginOperation(generation) != 2)) return false;
    const uint32_t wire = provisioning ? 2 : 1;
    queue.setGenerationFloor(generation);
    return reader.sendOperationFrame(MOTCHI_SP_V2_CANCEL, generation, *controller.cancellation(), acceptWrite, nullptr) &&
           readFrame(reader, MOTCHI_SP_V2_CANCELLED, wire + 1, wire) == PipeV2Reader::Result::Frame &&
           reader.post(queue);
}

inline bool deliverV2Cancelled(StartupController& controller, MonotonicClock clock, bool provisioning = false) {
    const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                       nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    StartupEventQueue queue;
    const bool delivered = queue.attach(window) && postV2Cancelled(controller, queue, clock, provisioning) &&
                           queue.drain(controller) == 1;
    queue.detach();
    if (window) DestroyWindow(window);
    return delivered;
}

}  // namespace startup_test
