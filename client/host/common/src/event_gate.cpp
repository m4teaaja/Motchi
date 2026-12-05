// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/event_gate.h"

#include "motchi/runtime_v1_reference.h"

namespace motchi::host {
namespace {
uint32_t surfaceFlags(const SurfaceFacts& facts) noexcept {
    return (facts.focused ? MOTCHI_RT_SURFACE_FOCUSED : 0u) |
           (facts.visible ? MOTCHI_RT_SURFACE_VISIBLE : 0u) |
           (facts.minimized ? MOTCHI_RT_SURFACE_MINIMIZED : 0u);
}

bool sameSurface(const motchi_rt_surface_info& left, const motchi_rt_surface_info& right) noexcept {
    return left.flags == right.flags && left.surface_handle == right.surface_handle &&
           left.client_width == right.client_width && left.client_height == right.client_height &&
           left.framebuffer_width == right.framebuffer_width &&
           left.framebuffer_height == right.framebuffer_height && left.dpi_x == right.dpi_x &&
           left.dpi_y == right.dpi_y;
}
}  // namespace

motchi_rt_status SurfaceTracker::validate(const SurfaceFacts& facts, motchi_rt_surface_info& out) const noexcept {
    if (facts.window != approvedWindow_ || approvedWindow_ == 0) return MOTCHI_RT_E_SURFACE_MISMATCH;
    out = {sizeof(out), surfaceFlags(facts), facts.window, 1,
           facts.minimized ? 0u : facts.clientWidth,
           facts.minimized ? 0u : facts.clientHeight,
           facts.minimized ? 0u : facts.framebufferWidth,
           facts.minimized ? 0u : facts.framebufferHeight,
           facts.dpiX, facts.dpiY};
    return motchi_rt_validate_surface(&out, approvedWindow_, 0);
}

bool SurfaceTracker::equalPublished(const motchi_rt_surface_info& surface) const noexcept {
    return havePublished_ && publishedRuntimeGeneration_ == session_.runtimeGeneration() &&
           sameSurface(published_, surface);
}

SurfaceResult SurfaceTracker::publishValidated(const SurfaceFacts& facts) noexcept {
    motchi_rt_surface_info next{};
    lastStatus_ = validate(facts, next);
    if (lastStatus_ == MOTCHI_RT_E_SURFACE_MISMATCH) {
        lastResult_ = SurfaceResult::RestartRequired;
        return lastResult_;
    }
    if (lastStatus_ != MOTCHI_RT_OK) {
        lastResult_ = SurfaceResult::Rejected;
        return lastResult_;
    }
    if (equalPublished(next)) {
        lastResult_ = SurfaceResult::Unchanged;
        return lastResult_;
    }

    lastStatus_ = session_.surface(next);
    if (lastStatus_ != MOTCHI_RT_OK) {
        lastResult_ = SurfaceResult::Rejected;
        return lastResult_;
    }
    published_ = next;
    publishedRuntimeGeneration_ = session_.runtimeGeneration();
    havePublished_ = true;
    lastResult_ = SurfaceResult::Published;
    return lastResult_;
}

SurfaceResult SurfaceTracker::publish(const SurfaceFacts& facts) noexcept {
    if (gate_) return gate_->surface(facts);
    return publishValidated(facts);
}

motchi_rt_status FrameGate::start(uint64_t handle, std::string_view root, uint32_t readyTimeoutMs) noexcept {
    if (sessionCallDepth_ || blockingDepth_) return MOTCHI_RT_E_REENTRANT;
    const uint32_t state = session_.state();
    if (state == MOTCHI_RT_STATE_STOPPING || state == MOTCHI_RT_STATE_QUARANTINED)
        return MOTCHI_RT_E_BUSY;
    if (state != MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_E_WRONG_STATE;
    ++lifetime_;
    hasDeferredSurface_ = false;
    pendingLifetime_ = lifetime_;
    enterSessionCall();
    const auto status = session_.start(handle, root, readyTimeoutMs);
    leaveSessionCall();
    flushDeferredSurface();
    return status;
}

void FrameGate::pump() noexcept {
    if (sessionCallDepth_ || blockingDepth_) return;
    enterSessionCall();
    session_.pump();
    leaveSessionCall();
    flushDeferredSurface();
}

void FrameGate::close() noexcept {
    if (sessionCallDepth_ || blockingDepth_) return;
    enterSessionCall();
    session_.close();
    leaveSessionCall();
    flushDeferredSurface();
}

bool FrameGate::frame(uint64_t nowNs, uint64_t syntheticIntervalNs) noexcept {
    if (sessionCallDepth_ || blockingDepth_ != 0) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    flushDeferredSurface();
    if (hasDeferredSurface_) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    enterSessionCall();
    const motchi_rt_status status = session_.frame(nowNs, syntheticIntervalNs);
    leaveSessionCall();
    flushDeferredSurface();
    return status == MOTCHI_RT_OK || status == MOTCHI_RT_DROPPED;
}

SurfaceResult FrameGate::surface(const SurfaceFacts& facts) noexcept {
    motchi_rt_surface_info candidate{};
    const auto validation = surfaces_.validate(facts, candidate);
    if (validation != MOTCHI_RT_OK) {
        const auto result = validation == MOTCHI_RT_E_SURFACE_MISMATCH ? SurfaceResult::RestartRequired
                                                                       : SurfaceResult::Rejected;
        surfaces_.reject(validation, result);
        return result;
    }
    if (sessionCallDepth_ || blockingDepth_ != 0 || hasDeferredSurface_) {
        deferredSurface_ = facts;
        hasDeferredSurface_ = true;
        pendingLifetime_ = lifetime_;
        if (!sessionCallDepth_ && blockingDepth_ == 0) flushDeferredSurface();
        return SurfaceResult::Deferred;
    }
    enterSessionCall();
    const SurfaceResult result = surfaces_.publishValidated(facts);
    leaveSessionCall();
    flushDeferredSurface();
    return result;
}

void FrameGate::endBlocking() noexcept {
    if (blockingDepth_ == 0) return;
    --blockingDepth_;
    if (blockingDepth_ == 0) flushDeferredSurface();
}

void FrameGate::leaveSessionCall() noexcept {
    if (sessionCallDepth_ == 0) return;
    --sessionCallDepth_;
}

void FrameGate::flushDeferredSurface() noexcept {
    if (sessionCallDepth_ || blockingDepth_ != 0 || flushingSurface_ || !hasDeferredSurface_) return;
    flushingSurface_ = true;
    for (uint32_t remaining = 2; hasDeferredSurface_ && remaining != 0; --remaining) {
        const SurfaceFacts latest = deferredSurface_;
        const uint64_t generation = pendingLifetime_;
        hasDeferredSurface_ = false;
        if (generation != lifetime_) continue;
        enterSessionCall();
        (void)surfaces_.publishValidated(latest);
        leaveSessionCall();
    }
    flushingSurface_ = false;
    if (hasDeferredSurface_) window_.wakeDispatch();
}

void TeardownGate::requestStop() noexcept {
    if (stopRequested_ && stopLifetime_ == gate_.lifetime()) return;
    stopRequested_ = true;
    stopLifetime_ = gate_.lifetime();
    completedLifetime_ = 0;
    gate_.close();
    if (!gate_.callActive()) gate_.pump();
}

void TeardownGate::pump() noexcept {
    if (stopRequested_ && stopLifetime_ == gate_.lifetime() && completedLifetime_ != stopLifetime_)
        gate_.close();
    gate_.pump();
    if (stopRequested_ && !gate_.callActive() && stopLifetime_ == gate_.lifetime() &&
        gate_.session_.state() == MOTCHI_RT_STATE_STOPPED)
        completedLifetime_ = stopLifetime_;
}

bool TeardownGate::windowDestroyPermitted() const noexcept {
    if (!stopRequested_ || gate_.callActive() || gate_.session_.state() != MOTCHI_RT_STATE_STOPPED ||
        stopLifetime_ != gate_.lifetime() ||
        completedLifetime_ != stopLifetime_) return false;
    return true;
}

bool TeardownGate::unloadPermitted() const noexcept {
    return windowDestroyPermitted();
}

}  // namespace motchi::host
