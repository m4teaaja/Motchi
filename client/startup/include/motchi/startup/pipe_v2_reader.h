#pragma once

#include "motchi/startup/controller.h"
#include "motchi/startup_pipe_v2.h"

namespace motchi::startup {

// One reader per independently authenticated, exclusively owned helper pipe pair.
// The transport worker owns all calls, including the bounded exact-read callback.
class PipeV2Reader final {
public:
    using ReadExact = bool (*)(void*, std::span<uint8_t>) noexcept;
    enum class Result { Frame, Stale, VersionUnsupported, Invalid };

    explicit PipeV2Reader(uint64_t authenticatedPeerPairId) noexcept : pairId_(authenticatedPeerPairId) {}
    PipeV2Reader(const PipeV2Reader&) = delete;
    PipeV2Reader& operator=(const PipeV2Reader&) = delete;
    [[nodiscard]] AuthenticatedPipePair receipt() const noexcept;
    // Returns the generation to use on the wire for DEVICE_AUTH or SELECT_BUILD.
    [[nodiscard]] uint32_t beginOperation(uint32_t controllerGeneration) noexcept;
    [[nodiscard]] Result read(ReadExact readExact, void* context) noexcept;
    // The pair owner validates payload semantics for Frame and Stale. Only Frame can be posted.
    [[nodiscard]] uint16_t type() const noexcept { return type_; }
    [[nodiscard]] std::span<const uint8_t> payload() const noexcept { return {payload_.data(), payloadSize_}; }
    // Publish the worker's sanitized decode of the current frame with its local provenance.
    // READY_CONSUMED still requires the separate host custody receipt.
    [[nodiscard]] bool post(StartupEventQueue& queue, ProviderEvent event) noexcept;

private:
    const uint64_t pairId_;
    uint32_t nextSequence_ = 1;
    uint32_t wireGeneration_ = 0;
    uint32_t controllerGeneration_ = 0;
    uint16_t type_ = 0;
    size_t payloadSize_ = 0;
    bool helloAccepted_ = false;
    bool closed_ = false;
    bool canPost_ = false;
    std::array<uint8_t, MOTCHI_SP_V2_MAX_PAYLOAD> payload_{};
};

}  // namespace motchi::startup
