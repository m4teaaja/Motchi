// Provenance: reference A native/src/overlay/overlay_host.cpp (SHA-256 c66d061528a82770c4ba349547d2b9fbb4afb91a87a950a244beb260d1ca22fb),
// adapted (S02): see recovery_policy.h.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/overlay/recovery_policy.h"

#include <algorithm>
#include <cmath>

namespace motchi::overlay {

using Status = gfx::Renderer::Status;

RecoveryPolicy::Decision RecoveryPolicy::onFrameStatus(Status status, double now) {
    Decision d;
    switch (status) {
        case Status::Ok:
            onFrameOk();
            d.at = now;
            return d;
        case Status::Busy: {
            // The previous use of the frame slot has not finished: skip, keep the request, retry.
            if (busySince_ == 0) busySince_ = now;
            const bool stalled = now - busySince_ > limits_.stallWarnSeconds;
            if (stalled && !stallWarned_) {
                stallWarned_ = true;
                d.warnStall = true;
            }
            d.action = Action::Retry;
            d.at = now + (stalled ? limits_.stalledRetrySeconds : limits_.busyRetrySeconds);
            return d;
        }
        case Status::DeviceLost: d.action = Action::LoseDevice; return d;
        case Status::SurfaceLost:
            if (++consecutiveFailures_ > limits_.maxConsecutiveFailures) {
                d.action = Action::LoseDevice;
                return d;
            }
            d.action = Action::RecreateSurfaceThenRetry;
            d.at = now + limits_.surfaceBackoffSeconds * consecutiveFailures_;
            return d;
        case Status::OutOfMemory:
        case Status::Error:
            if (++consecutiveFailures_ > limits_.maxConsecutiveFailures) {
                d.action = Action::LoseDevice;
                return d;
            }
            d.action = Action::Retry;
            d.at = now + limits_.failureBackoffSeconds * consecutiveFailures_;
            return d;
    }
    d.action = Action::LoseDevice;
    return d;
}

void RecoveryPolicy::onFrameOk() {
    consecutiveFailures_ = 0;
    busySince_ = 0;
    stallWarned_ = false;
}

int RecoveryPolicy::lossesInWindow(double now) const {
    int n = 0;
    for (size_t k = 0; k < lossCount_; ++k) {
        const double t = losses_[(lossHead_ + losses_.size() - 1 - k) % losses_.size()];
        if (now - t <= limits_.lossWindowSeconds) ++n;
    }
    return n;
}

RecoveryPolicy::Decision RecoveryPolicy::onDeviceLost(double now) {
    losses_[lossHead_] = now;
    lossHead_ = (lossHead_ + 1) % losses_.size();
    lossCount_ = std::min(lossCount_ + 1, losses_.size());
    gpuRetries_ = 0;
    consecutiveFailures_ = 0;
    busySince_ = 0;
    stallWarned_ = false;
    Decision d;
    if (lossesInWindow(now) > limits_.maxDeviceLosses) {
        d.action = Action::Disable;
        return d;
    }
    d.action = Action::Retry;
    d.at = now;  // A: retry right away on the next loop iteration
    return d;
}

RecoveryPolicy::Decision RecoveryPolicy::onRecreateFailed(double now) {
    Decision d;
    if (++gpuRetries_ > limits_.maxGpuRetries) {
        d.action = Action::Disable;
        return d;
    }
    d.action = Action::Retry;
    d.at = now + std::min(limits_.gpuRetryCapSeconds, limits_.gpuRetryBaseSeconds * std::pow(2.0, gpuRetries_));
    return d;
}

void RecoveryPolicy::onRecreated() {
    gpuRetries_ = 0;
    consecutiveFailures_ = 0;
}

}  // namespace motchi::overlay
