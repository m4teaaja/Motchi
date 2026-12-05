#pragma once

#include "motchi/startup/controller.h"
#include "motchi/startup_pipe_v2.h"

namespace motchi::startup {

namespace launch { struct StandaloneAdapterTestAccess; }

// One reader per independently authenticated, exclusively owned helper pipe pair.
// The transport worker owns reads, writes and both directions' generation budget.
class PipeV2Reader final {
    friend struct launch::StandaloneAdapterTestAccess;
public:
    using ReadExact = bool (*)(void*, std::span<uint8_t>) noexcept;
    using WriteFrame = bool (*)(void*, uint16_t, uint32_t, const HandoffNonce&) noexcept;
    using WritePayloadFrame = bool (*)(void*, uint16_t, uint32_t, std::span<const uint8_t>) noexcept;
    enum class Result { Frame, Stale, VersionUnsupported, Invalid };

    explicit PipeV2Reader(uint64_t authenticatedPeerPairId, MonotonicClock clock = startupMonotonicMs) noexcept
        : pairId_(authenticatedPeerPairId), clock_(clock) {}
    PipeV2Reader(const PipeV2Reader&) = delete;
    PipeV2Reader& operator=(const PipeV2Reader&) = delete;
    [[nodiscard]] AuthenticatedPipePair receipt() const noexcept;
    // Reserves the outbound DEVICE_AUTH or SELECT_BUILD frame and returns its wire generation.
    // S08 has one authentication and at most one selection per pair. Close after a failed write.
    [[nodiscard]] uint32_t beginOperation(uint32_t controllerGeneration) noexcept;
    // Begin a DEVICE_AUTH or SELECT_BUILD generation and write its exact fixed payload.
    // The transport worker owns this call together with read() and all later sends.
    [[nodiscard]] bool beginOperationFrame(uint16_t type, uint32_t controllerGeneration,
                                           std::span<const uint8_t> payload,
                                           WritePayloadFrame write, void* context) noexcept;
    // Charge before writing. A CANCEL becomes outstanding only after the owner writes it.
    [[nodiscard]] bool sendOperationFrame(uint16_t type, uint32_t controllerGeneration,
                                          const Cancellation& cancellation, WriteFrame write, void* context) noexcept;
    [[nodiscard]] bool sendOperationPayload(uint16_t type, uint32_t controllerGeneration,
                                            const Cancellation& cancellation,
                                            std::span<const uint8_t> payload,
                                            WritePayloadFrame write, void* context) noexcept;
    [[nodiscard]] bool sendShutdownFrame(WritePayloadFrame write, void* context) noexcept;
    [[nodiscard]] Result read(ReadExact readExact, void* context) noexcept;
    [[nodiscard]] uint16_t type() const noexcept { return type_; }
    [[nodiscard]] bool correlatedCancel() const noexcept { return correlatedCancel_; }
    // Available only to the single transport owner between read() and post().
    [[nodiscard]] const std::optional<ProviderEvent>& decodedEvent() const noexcept { return decoded_; }
    // Publish the validated frame. Only READY_CONSUMED takes separate host-owned data.
    [[nodiscard]] bool post(StartupEventQueue& queue, CustodyReceipt custody = {}) noexcept;

private:
    [[nodiscard]] bool charge(uint32_t wireGeneration) noexcept;
    [[nodiscard]] bool acceptCurrent(uint16_t type, const ProviderEvent& event) noexcept;
    const uint64_t pairId_;
    const MonotonicClock clock_;
    uint32_t nextSequence_ = 1;
    uint32_t wireGeneration_ = 0;       // Per-pipe protocol namespace.
    uint32_t controllerGeneration_ = 0; // StartupController/Cancellation namespace.
    std::array<uint16_t, 2> frameCounts_{};
    uint16_t type_ = 0;
    bool helloAccepted_ = false;
    bool closed_ = false;
    bool authenticated_ = false;
    bool cancelSent_ = false;
    bool cancelled_ = false;
    bool consumeSent_ = false;
    bool consumed_ = false;
    bool outcomeSent_ = false;
    bool correlatedCancel_ = false;
    Progress progress_{};
    HandoffNonce offeredNonce_{};
    uint64_t offerDeadlineMs_ = 0;
    std::optional<ProviderEvent> decoded_;
};

}  // namespace motchi::startup
