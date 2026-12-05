// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <vector>

#include "motchi/startup/launch/handshake.h"
#include "motchi/startup/launch/image_pin.h"
#include "motchi/startup/launch/adapter_custody.h"
#include "motchi/startup/pipe_v2_reader.h"

namespace motchi::startup::launch {

// Owns one independently pinned Go helper process and its private inherited
// stdin/stdout pair. All frame reads and writes stay on one transport owner.
class HelperProcess final {
    // Defined only by startup unit tests, which replace the pipe byte source.
    // No public member can redirect transport I/O.
    friend struct HelperProcessTestAccess;
    friend struct StandaloneAdapterTestAccess;

public:
    using ReadPoll = bool (*)(void*) noexcept;
    enum class CancelGate : uint8_t { Wait, Write, Abort, Settled };
    using BeforeCancelWrite = CancelGate (*)(void*) noexcept;
    using ReadChunk = bool (*)(void*, std::span<uint8_t>, size_t&) noexcept;
    using WriteChunk = bool (*)(void*, std::span<const uint8_t>) noexcept;
    using TestTerminate = void (*)(void*) noexcept;
    using BeforeExitObserve = void (*)(void*) noexcept;
    HelperProcess() = default;
    HelperProcess(const HelperProcess&) = delete;
    HelperProcess& operator=(const HelperProcess&) = delete;
    ~HelperProcess() { (void)terminate(); }

    [[nodiscard]] bool start(const StartupLaunchContext& context, PipeV2Reader& reader,
                             Cancellation& cancellation, HANDLE supervisorLease = nullptr) noexcept;
    // Controller generation for Cancellation/deadline state, independent of the
    // per-pipe wire generation carried by frames.
    void setCancellationGeneration(uint32_t generation) noexcept {
        if (generation != 0 && generation_ != generation) { generation_ = generation; cancelSent_ = false; }
    }
    void setReadPoll(ReadPoll callback, void* context) noexcept { readPoll_ = callback; readPollContext_ = context; }
    void setBeforeCancelWrite(BeforeCancelWrite callback, void* context) noexcept {
        beforeCancelWrite_ = callback; beforeCancelWriteContext_ = context;
    }
    void requestStop() noexcept { stopRequested_.request(); }
    // A quarantined helper was never seen to exit, so it still counts as running.
    [[nodiscard]] bool running() const noexcept { return quarantined_ || static_cast<bool>(process_); }
    [[nodiscard]] bool quarantined() const noexcept { return quarantined_; }
    [[nodiscard]] bool cancelSent() const noexcept { return cancelSent_; }
    [[nodiscard]] uint32_t processId() const noexcept { return processId_; }
    [[nodiscard]] bool readExact(std::span<uint8_t> bytes) noexcept;
    [[nodiscard]] bool writePayload(uint16_t type, uint32_t generation,
                                    std::span<const uint8_t> payload) noexcept;
    [[nodiscard]] bool writeNonce(uint16_t type, uint32_t generation,
                                  const HandoffNonce& nonce) noexcept;
    [[nodiscard]] bool waitForExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept;
    [[nodiscard]] bool terminate() noexcept;
    void quarantine() noexcept;
    [[nodiscard]] bool cleanupMayBeActive() const noexcept {
        return cancelAttempted_ || cancelSent_ || outcomeMayClean_ || shutdownAttempted_ || quarantined_;
    }
    [[nodiscard]] uint64_t cleanupDeadline() const noexcept { return cleanupDeadline_; }

    [[nodiscard]] static bool readCallback(void* context, std::span<uint8_t> bytes) noexcept;
    [[nodiscard]] static bool writePayloadCallback(void* context, uint16_t type, uint32_t generation,
                                                   std::span<const uint8_t> payload) noexcept;
    [[nodiscard]] static bool writeNonceCallback(void* context, uint16_t type, uint32_t generation,
                                                  const HandoffNonce& nonce) noexcept;

private:
    [[nodiscard]] bool readExactBefore(uint8_t* bytes, size_t size, uint64_t deadline) noexcept;
    [[nodiscard]] bool writeFrame(uint16_t type, uint32_t generation,
                                  std::span<const uint8_t> payload) noexcept;
    [[nodiscard]] bool writeAll(std::span<const uint8_t> bytes, uint64_t deadline) noexcept;
    void reset() noexcept;

    VerifiedImagePin image_;
    detail::Handle job_;
    detail::Handle process_;
    detail::Handle parentInput_;
    detail::Handle parentOutput_;
    PipeV2Reader* reader_ = nullptr;
    Cancellation* cancellation_ = nullptr;
    ReadPoll readPoll_ = nullptr;
    void* readPollContext_ = nullptr;
    detail::StopRequestLatch stopRequested_;
    uint32_t processId_ = 0;
    uint32_t generation_ = 0;  // Controller namespace: Cancellation and cleanup proof.
    uint32_t wireGeneration_ = 0;  // Current PipeV2Reader operation namespace.
    uint32_t outputSequence_ = 0;
    uint64_t deadline_ = 0;
    uint64_t cleanupDeadline_ = 0;
    bool cancelAttempted_ = false;
    bool cancelSent_ = false;
    bool outcomeMayClean_ = false;
    bool shutdownAttempted_ = false;
    bool quarantined_ = false;
    bool jobAssigned_ = false;
    BeforeCancelWrite beforeCancelWrite_ = nullptr;
    void* beforeCancelWriteContext_ = nullptr;
    ReadChunk testRead_ = nullptr;
    WriteChunk testWrite_ = nullptr;
    TestTerminate testTerminate_ = nullptr;
    void* testIoContext_ = nullptr;
    // Test-only: runs after an empty pipe peek and before the exit observation.
    BeforeExitObserve testBeforeExitObserve_ = nullptr;
    void* testBeforeExitContext_ = nullptr;
};

}  // namespace motchi::startup::launch
