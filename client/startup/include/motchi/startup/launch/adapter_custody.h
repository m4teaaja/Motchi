// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace motchi::startup::launch::detail {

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
    void begin(uint32_t generation, bool helperRetired, bool hostRetired) noexcept {
        if (generation == 0) return;
        if (generation_ != generation) {
            helperRetired_ = false;
            hostRetired_ = false;
        }
        generation_ = generation;
        helperRetired_ = helperRetired_ || helperRetired;
        hostRetired_ = hostRetired_ || hostRetired;
    }

    void update(uint32_t generation, bool helperRetired, bool hostRetired) noexcept {
        if (generation != generation_) return;
        helperRetired_ = helperRetired_ || helperRetired;
        hostRetired_ = hostRetired_ || hostRetired;
    }

    template<class RecordHelper, class RecordHost>
    [[nodiscard]] bool publishWhenRequested(uint32_t requestedGeneration,
                                             RecordHelper&& recordHelper,
                                             RecordHost&& recordHost) noexcept {
        if (generation_ == 0 || generation_ != requestedGeneration) return false;
        if (helperRetired_) std::forward<RecordHelper>(recordHelper)(generation_);
        if (hostRetired_) std::forward<RecordHost>(recordHost)(generation_);
        if (!helperRetired_ || !hostRetired_) return false;
        generation_ = 0;
        helperRetired_ = false;
        hostRetired_ = false;
        return true;
    }

    [[nodiscard]] bool replacementAllowed() const noexcept {
        return generation_ == 0 || (helperRetired_ && hostRetired_);
    }

    [[nodiscard]] bool pending() const noexcept { return generation_ != 0; }
    [[nodiscard]] uint32_t generation() const noexcept { return generation_; }

private:
    uint32_t generation_ = 0;
    bool helperRetired_ = false;
    bool hostRetired_ = false;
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
