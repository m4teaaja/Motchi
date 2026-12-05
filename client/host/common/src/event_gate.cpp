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
    return publishValidated(facts);
}

bool FrameGate::frame(uint64_t nowNs, uint64_t syntheticIntervalNs) noexcept {
    if (delivering_ || blockingDepth_ != 0) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    flushDeferredSurface();
    delivering_ = true;
    const motchi_rt_status status = session_.frame(nowNs, syntheticIntervalNs);
    leaveDelivery();
    flushDeferredSurface();
    return status == MOTCHI_RT_OK || status == MOTCHI_RT_DROPPED;
}

SurfaceResult FrameGate::surface(const SurfaceFacts& facts) noexcept {
    if (delivering_ || blockingDepth_ != 0 || hasDeferredSurface_) {
        deferredSurface_ = facts;
        hasDeferredSurface_ = true;
        if (!delivering_ && blockingDepth_ == 0) flushDeferredSurface();
        return SurfaceResult::Deferred;
    }
    delivering_ = true;
    const SurfaceResult result = surfaces_.publishValidated(facts);
    leaveDelivery();
    flushDeferredSurface();
    return result;
}

void FrameGate::endBlocking() noexcept {
    if (blockingDepth_ == 0) return;
    --blockingDepth_;
    if (blockingDepth_ == 0) flushDeferredSurface();
}

void FrameGate::leaveDelivery() noexcept {
    delivering_ = false;
}

void FrameGate::flushDeferredSurface() noexcept {
    if (delivering_ || blockingDepth_ != 0 || flushingSurface_ || !hasDeferredSurface_) return;
    const SurfaceFacts latest = deferredSurface_;
    hasDeferredSurface_ = false;
    flushingSurface_ = true;
    delivering_ = true;
    (void)surfaces_.publishValidated(latest);
    delivering_ = false;
    flushingSurface_ = false;
}

void TeardownGate::requestStop() noexcept {
    if (stopRequested_) return;
    stopRequested_ = true;
    session_.close();
}

bool TeardownGate::windowDestroyPermitted() const noexcept {
    return stopRequested_ && session_.state() == MOTCHI_RT_STATE_STOPPED;
}

bool TeardownGate::unloadPermitted() const noexcept {
    return windowDestroyPermitted();
}

}  // namespace motchi::host
