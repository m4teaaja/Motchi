// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include "motchi/startup/launch/handshake.h"
#include "motchi/startup/launch/image_pin.h"

namespace motchi::startup::launch {

// Owns one suspended-then-resumed fixed runtime child. The process remains in
// a kill-on-close job and the exact image/ancestor pins remain held until this
// owner observes child exit or tears down a failed startup attempt.
class RuntimeProcess final {
public:
    RuntimeProcess() = default;
    RuntimeProcess(const RuntimeProcess&) = delete;
    RuntimeProcess& operator=(const RuntimeProcess&) = delete;
    RuntimeProcess(RuntimeProcess&&) noexcept = default;
    RuntimeProcess& operator=(RuntimeProcess&&) noexcept = default;

    [[nodiscard]] bool start(VerifiedImagePin&& image, const VerifiedHandoff& handoff,
                             uint32_t generation, uint64_t pairId, uint64_t expiresMs,
                             const Cancellation& cancellation, bool showWindow = true) noexcept;
    [[nodiscard]] bool running() const noexcept { return static_cast<bool>(process_); }
    [[nodiscard]] uint32_t processId() const noexcept { return processId_; }
    [[nodiscard]] uint32_t runtimeGeneration() const noexcept { return runtimeGeneration_; }
    void allowScopedCleanup() noexcept { scopedCleanupAuthorized_ = true; }
    [[nodiscard]] bool cleanupSucceeded() const noexcept { return cleanupSucceeded_; }
    [[nodiscard]] bool pollCleanup() noexcept;
    [[nodiscard]] bool waitForExit(uint32_t timeoutMs, uint32_t& exitCode) noexcept;
    [[nodiscard]] bool terminateStartup(uint32_t waitMs = 2'000) noexcept;

private:
    VerifiedImagePin image_;
    detail::Handle job_;
    detail::Handle process_;
    std::wstring settingsRoot_;
    std::wstring workingDirectory_;
    uint64_t pairId_ = 0;
    uint32_t processId_ = 0;
    uint32_t runtimeGeneration_ = 0;
    bool scopedCleanupAuthorized_ = false;
    bool cleanupSucceeded_ = true;
    bool cleanupPending_ = false;
    bool stagedImageRetired_ = false;
    bool jobAssigned_ = false;
};

}  // namespace motchi::startup::launch
