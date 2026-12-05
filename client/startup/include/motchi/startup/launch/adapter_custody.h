// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace motchi::startup::launch::detail {

enum class HelperControlFrame : uint8_t { None, Cancel, Shutdown };

// Outstanding work must get its correlated CANCELLED opportunity before the
// helper is asked to leave. Settled ERROR and a received cancellation ACK may
// both be followed by SHUTDOWN.
[[nodiscard]] constexpr HelperControlFrame nextHelperControlFrame(bool settledError, bool cancelledAck,
                                                                  bool cancelSent) noexcept {
    if (settledError || cancelledAck) return HelperControlFrame::Shutdown;
    return cancelSent ? HelperControlFrame::None : HelperControlFrame::Cancel;
}

class DeferredOutcomeRetirement final {
public:
    void request(uint32_t generation) noexcept {
        if (generation != 0) generation_.store(generation, std::memory_order_release);
    }

    [[nodiscard]] bool take(uint32_t generation) noexcept {
        return generation != 0 && generation_.compare_exchange_strong(
            generation, 0, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    [[nodiscard]] bool requested(uint32_t generation) const noexcept {
        return generation != 0 && generation_.load(std::memory_order_acquire) == generation;
    }

private:
    std::atomic<uint32_t> generation_{0};
};

class StopRequestLatch final {
public:
    void request() noexcept { requested_.store(true, std::memory_order_release); }
    void startAttempt() noexcept {}  // A concurrent stop is terminal and cannot be cleared here.
    [[nodiscard]] bool requested() const noexcept { return requested_.load(std::memory_order_acquire); }
    [[nodiscard]] bool helloAllowed() const noexcept { return !requested(); }
private:
    std::atomic<bool> requested_{false};
};

class PendingRetirementProofs final {
public:
    void begin(uint32_t generation, bool helperExited, bool hostRetired,
               bool helperCleanupProven = false) noexcept {
        if (generation == 0) return;
        if (generation_ != generation) {
            helperExited_ = false;
            helperCleanupProven_ = false;
            hostRetired_ = false;
        }
        generation_ = generation;
        helperExited_ = helperExited_ || helperExited;
        helperCleanupProven_ = helperCleanupProven_ || helperCleanupProven;
        hostRetired_ = hostRetired_ || hostRetired;
    }

    void update(uint32_t generation, bool helperExited, bool hostRetired,
                bool helperCleanupProven = false) noexcept {
        if (generation != generation_) return;
        helperExited_ = helperExited_ || helperExited;
        helperCleanupProven_ = helperCleanupProven_ || helperCleanupProven;
        hostRetired_ = hostRetired_ || hostRetired;
    }

    template<class RecordHelper, class RecordHost>
    [[nodiscard]] bool publishWhenRequested(uint32_t requestedGeneration,
                                             RecordHelper&& recordHelper,
                                             RecordHost&& recordHost) noexcept {
        if (generation_ == 0 || generation_ != requestedGeneration) return false;
        if (helperExited_ && helperCleanupProven_)
            std::forward<RecordHelper>(recordHelper)(generation_);
        if (hostRetired_) std::forward<RecordHost>(recordHost)(generation_);
        if (!helperExited_ || !helperCleanupProven_ || !hostRetired_) return false;
        generation_ = 0;
        helperExited_ = false;
        helperCleanupProven_ = false;
        hostRetired_ = false;
        return true;
    }

    [[nodiscard]] bool replacementAllowed() const noexcept {
        return generation_ == 0 || (helperExited_ && helperCleanupProven_ && hostRetired_);
    }

    [[nodiscard]] bool pending() const noexcept { return generation_ != 0; }
    [[nodiscard]] uint32_t generation() const noexcept { return generation_; }

private:
    uint32_t generation_ = 0;
    bool helperExited_ = false;
    bool helperCleanupProven_ = false;
    bool hostRetired_ = false;
};

class CancelWriteGate final {
public:
    void begin(uint64_t deadlineMs) noexcept {
        deadlineMs_ = deadlineMs;
        timedOut_ = false;
    }

    [[nodiscard]] bool mayWrite(bool runtimePinsReleased, uint64_t nowMs) noexcept {
        if (runtimePinsReleased) return true;
        if (deadlineMs_ != 0 && nowMs >= deadlineMs_) {
            timedOut_ = true;
            return true;  // Preserve cancellation delivery; host retirement remains unproven.
        }
        return false;
    }

    [[nodiscard]] bool timedOut() const noexcept { return timedOut_; }

private:
    uint64_t deadlineMs_ = 0;
    bool timedOut_ = false;
};

class HelperCleanupProof final {
public:
    void begin(uint32_t generation) noexcept {
        generation_ = generation;
        processExited_ = false;
        cleanupProven_ = false;
        settledError_ = false;
        shutdownSent_ = false;
    }

    void settledError(uint32_t generation) noexcept {
        if (generation == generation_) settledError_ = true;
    }

    void cancelled(uint32_t generation, bool correlated, bool timely) noexcept {
        if (generation == generation_ && correlated && timely) cleanupProven_ = true;
    }

    void shutdownSent(uint32_t generation) noexcept {
        if (generation == generation_) shutdownSent_ = true;
    }

    void successfulHandoffExit(uint32_t generation, bool observed, uint32_t exitCode) noexcept {
        if (generation == generation_ && observed && exitCode == 0) cleanupProven_ = true;
    }

    void processExit(uint32_t generation, bool observed, uint32_t exitCode) noexcept {
        if (generation != generation_ || !observed) return;
        processExited_ = true;
        if (settledError_ && shutdownSent_ && exitCode == 0) cleanupProven_ = true;
    }

    [[nodiscard]] bool processExited() const noexcept { return processExited_; }
    [[nodiscard]] bool cleanupProven() const noexcept { return cleanupProven_; }
    [[nodiscard]] bool helperRetired() const noexcept { return processExited_ && cleanupProven_; }

private:
    uint32_t generation_ = 0;
    bool processExited_ = false;
    bool cleanupProven_ = false;
    bool settledError_ = false;
    bool shutdownSent_ = false;
};

template<class ReleasePin, class SendCancel>
[[nodiscard]] bool releasePinBeforeCancel(ReleasePin&& releasePin, SendCancel&& sendCancel) {
    std::forward<ReleasePin>(releasePin)();
    return std::forward<SendCancel>(sendCancel)();
}

template<class ReleaseHostPin, class WriteCancel>
[[nodiscard]] bool beforeCancelWrite(ReleaseHostPin&& releaseHostPin, WriteCancel&& writeCancel) {
    if (!std::forward<ReleaseHostPin>(releaseHostPin)()) return false;
    return std::forward<WriteCancel>(writeCancel)();
}

template<class PublishFinished>
void publishRuntimeFinishedIfTerminated(bool wasRunning, bool stillRunning, PublishFinished&& publishFinished) {
    if (wasRunning && !stillRunning) std::forward<PublishFinished>(publishFinished)();
}

template<class Cleanup, class OnSuccess>
[[nodiscard]] bool retryCleanup(bool& cleanupSucceeded, Cleanup&& cleanup, OnSuccess&& onSuccess) {
    if (!cleanupSucceeded) cleanupSucceeded = std::forward<Cleanup>(cleanup)();
    if (cleanupSucceeded) std::forward<OnSuccess>(onSuccess)();
    return cleanupSucceeded;
}

}  // namespace motchi::startup::launch::detail
