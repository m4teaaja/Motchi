// Provenance: reference A native/src/overlay/overlay_host.cpp (SHA-256 c66d061528a82770c4ba349547d2b9fbb4afb91a87a950a244beb260d1ca22fb),
// adapted (S02): the reaction to every renderer status (onRenderStatus), the device-recreation backoff
// (retryGpu) and their constants were extracted into a pure, GPU-free state machine so the policy is unit
// tested with the same code the overlay runs. New: a bounded device-loss budget (A reset its retry counter on
// every loss, so a device that is lost again after every recreation was retried forever).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <array>
#include <cstdint>

#include "motchi/gfx/renderer.h"

namespace motchi::overlay {

struct RecoveryLimits {
    double busyRetrySeconds = 0.004;     // A: retry a busy frame slot after 4 ms...
    double stalledRetrySeconds = 0.25;   // ...or 250 ms once the GPU has been busy for
    double stallWarnSeconds = 5.0;       // ...more than 5 s (warned once per stall)
    int maxConsecutiveFailures = 5;      // A kMaxConsecutiveFailures: then recreate the device
    double failureBackoffSeconds = 0.05; // A: OOM/error retry after 50 ms x consecutive failures
    double surfaceBackoffSeconds = 0.02; // A: surface recreation after 20 ms x consecutive failures
    int maxGpuRetries = 6;               // A kMaxGpuRetries: device recreation attempts per loss
    double gpuRetryBaseSeconds = 0.25;   // A: min(8 s, 0.25 s x 2^attempt)
    double gpuRetryCapSeconds = 8.0;
    int maxDeviceLosses = 5;             // new: losses tolerated within lossWindowSeconds
    double lossWindowSeconds = 120.0;
};

class RecoveryPolicy {
public:
    enum class Action {
        Retry,                    // keep the frame request; render again no earlier than `at`
        RecreateSurfaceThenRetry, // idle-wait, destroy the swap chain, render again at `at`
        LoseDevice,               // release everything (after GPU idle) and recreate the device
        Disable,                  // bounded recovery exhausted: overlay disabled until stopped
    };
    struct Decision {
        Action action = Action::Retry;
        double at = 0;
        bool warnStall = false;  // first time a busy stall exceeded stallWarnSeconds
    };

    explicit RecoveryPolicy(RecoveryLimits limits = {}) : limits_(limits) {}

    [[nodiscard]] const RecoveryLimits& limits() const { return limits_; }

    // Reaction to a failed frame (status != Ok). DeviceLost always yields LoseDevice.
    Decision onFrameStatus(gfx::Renderer::Status status, double now);
    // A frame was presented.
    void onFrameOk();
    // The device was lost (or recreated by policy) and its objects were released. Retry at `at`, or Disable
    // once more than maxDeviceLosses losses happened within lossWindowSeconds.
    Decision onDeviceLost(double now);
    // Device recreation failed. Retry with exponential backoff, Disable after maxGpuRetries.
    Decision onRecreateFailed(double now);
    void onRecreated();

    [[nodiscard]] int consecutiveFailures() const { return consecutiveFailures_; }
    [[nodiscard]] int gpuRetries() const { return gpuRetries_; }
    [[nodiscard]] int lossesInWindow(double now) const;
    [[nodiscard]] double busySince() const { return busySince_; }

private:
    RecoveryLimits limits_;
    int consecutiveFailures_ = 0;
    int gpuRetries_ = 0;
    double busySince_ = 0;
    bool stallWarned_ = false;
    std::array<double, 16> losses_{};  // ring of recent loss times (bounded)
    size_t lossHead_ = 0;
    size_t lossCount_ = 0;
};

}  // namespace motchi::overlay
