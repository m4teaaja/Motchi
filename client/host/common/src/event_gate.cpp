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

FrameGate::FrameGate(const motchi_rt_api_v1& api, WindowPort& window, uint64_t approvedWindow) noexcept
    : window_(window), approvedWindow_(approvedWindow), session_(api, window) {}

FrameGate::CallScope::CallScope(FrameGate& gate) noexcept : gate_(gate) {
    if (gate_.callDepth_ == 0) gate_.surfaceDeliveriesThisCall_ = 0;
    ++gate_.callDepth_;
}
FrameGate::CallScope::~CallScope() noexcept { gate_.leaveCall(); }
FrameGate::SessionScope::SessionScope(FrameGate& gate) noexcept : gate_(gate) { ++gate_.sessionCallDepth_; }
FrameGate::SessionScope::~SessionScope() noexcept { --gate_.sessionCallDepth_; }

FrameGate::BlockingScope::BlockingScope(FrameGate& gate) noexcept : gate_(&gate) { ++gate_->blockingDepth_; }
FrameGate::BlockingScope::~BlockingScope() noexcept {
    if (gate_) gate_->leaveBlocking();
}

bool FrameGate::validate(const SurfaceFacts& facts, motchi_rt_surface_info& out) const noexcept {
    if (approvedWindow_ == 0 || facts.window != approvedWindow_) return false;
    out = {sizeof(out), surfaceFlags(facts), facts.window, 1,
           facts.minimized ? 0u : facts.clientWidth,
           facts.minimized ? 0u : facts.clientHeight,
           facts.minimized ? 0u : facts.framebufferWidth,
           facts.minimized ? 0u : facts.framebufferHeight,
           facts.dpiX, facts.dpiY};
    return motchi_rt_validate_surface(&out, approvedWindow_, 0) == MOTCHI_RT_OK;
}

bool FrameGate::usable(const SurfaceFacts& facts) const noexcept {
    return facts.focused && facts.visible && !facts.minimized && facts.clientWidth != 0 &&
           facts.clientHeight != 0 && facts.framebufferWidth != 0 && facts.framebufferHeight != 0;
}

void FrameGate::rememberSurface(const SurfaceFacts& facts) noexcept {
    const bool lostUsability = facts.minimized || facts.clientWidth == 0 || facts.clientHeight == 0 ||
                               facts.framebufferWidth == 0 || facts.framebufferHeight == 0;
    if (havePendingSurface_) {
        lostFocus_ = lostFocus_ || !facts.focused;
        lostVisibility_ = lostVisibility_ || !facts.visible;
        lostUsability_ = lostUsability_ || lostUsability;
    } else {
        lostFocus_ = !facts.focused;
        lostVisibility_ = !facts.visible;
        lostUsability_ = lostUsability;
    }
    pendingSurface_ = facts;
    havePendingSurface_ = true;
}

void FrameGate::clearPending() noexcept {
    havePendingSurface_ = false;
    lostFocus_ = false;
    lostVisibility_ = false;
    lostUsability_ = false;
}

void FrameGate::publish(const SurfaceFacts& facts) noexcept {
    if (busy() || closeLatched_) {
        rememberSurface(facts);
        surfaceResult_ = SurfaceResult::Deferred;
        return;
    }
    motchi_rt_surface_info next{};
    if (!validate(facts, next)) {
        surfaceStatus_ = facts.window != approvedWindow_ ? MOTCHI_RT_E_SURFACE_MISMATCH : MOTCHI_RT_E_INVALID_ARGUMENT;
        surfaceResult_ = facts.window != approvedWindow_ ? SurfaceResult::RestartRequired : SurfaceResult::Rejected;
        return;
    }
    if (havePublishedSurface_ && publishedRuntimeGeneration_ == session_.runtimeGeneration() &&
        sameSurface(publishedSurface_, next)) {
        surfaceStatus_ = MOTCHI_RT_OK;
        surfaceResult_ = SurfaceResult::Unchanged;
        return;
    }
    {
        SessionScope dispatch(*this);
        surfaceStatus_ = session_.surface(next);
    }
    ++surfaceDeliveriesThisCall_;
    if (surfaceStatus_ == MOTCHI_RT_OK) {
        publishedSurface_ = next;
        publishedRuntimeGeneration_ = session_.runtimeGeneration();
        havePublishedSurface_ = true;
        surfaceResult_ = SurfaceResult::Published;
    } else {
        surfaceResult_ = SurfaceResult::Rejected;
    }
}

motchi_rt_status FrameGate::start(std::string_view root, uint32_t readyTimeoutMs) noexcept {
    if (busy()) return MOTCHI_RT_E_REENTRANT;
    const uint32_t currentState = session_.state();
    if (currentState == MOTCHI_RT_STATE_STOPPING || currentState == MOTCHI_RT_STATE_QUARANTINED)
        return MOTCHI_RT_E_BUSY;
    if (currentState != MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_E_WRONG_STATE;
    if (closeLatched_ && !closeExecuted_) return MOTCHI_RT_E_REENTRANT;
    if (approvedWindow_ == 0) return MOTCHI_RT_E_INVALID_ARGUMENT;

    CallScope call(*this);
    clearPending();
    havePublishedSurface_ = false;
    closeLatched_ = false;
    closeExecuted_ = false;
    lifetimeStarted_ = true;
    ++lifetime_;
    motchi_rt_status status;
    {
        SessionScope dispatch(*this);
        status = session_.start(approvedWindow_, root, readyTimeoutMs);
    }
    return status;
}

SurfaceResult FrameGate::surface(const SurfaceFacts& facts) noexcept {
    motchi_rt_surface_info candidate{};
    if (!validate(facts, candidate)) {
        return facts.window != approvedWindow_ ? SurfaceResult::RestartRequired : SurfaceResult::Rejected;
    }
    if (closeLatched_) return SurfaceResult::Deferred;
    CallScope call(*this);
    if (busy() || havePendingSurface_) {
        rememberSurface(facts);
        surfaceResult_ = SurfaceResult::Deferred;
        return surfaceResult_;
    }
    publish(facts);
    return surfaceResult_;
}

void FrameGate::flushSurfaces() noexcept {
    if (busy() || closeLatched_) return;
    while (havePendingSurface_ && surfaceDeliveriesThisCall_ < 2 && !busy() && !closeLatched_) {
        const SurfaceFacts newest = pendingSurface_;
        const bool restoreNewer = usable(newest) && (lostFocus_ || lostVisibility_ || lostUsability_);
        const bool lostFocus = lostFocus_;
        const bool lostVisibility = lostVisibility_;
        const bool lostUsability = lostUsability_;
        clearPending();
        if (restoreNewer) {
            SurfaceFacts lost = newest;
            if (lostFocus) lost.focused = false;
            if (lostVisibility) lost.visible = false;
            if (lostUsability) lost.minimized = true;
            publish(lost);
            if (busy() || closeLatched_) {
                if (!havePendingSurface_) rememberSurface(newest);
                break;
            }
            if (havePendingSurface_) continue;
        }
        if (busy() || closeLatched_) {
            if (!havePendingSurface_) rememberSurface(newest);
            break;
        }
        publish(newest);
    }
    if (havePendingSurface_ && !busy()) window_.wakeDispatch();
}

void FrameGate::service() noexcept {
    if (busy()) return;
    if (closeLatched_) {
        if (!closeExecuted_) {
            clearPending();
            closeExecuted_ = true;
            SessionScope dispatch(*this);
            session_.close();
        }
        return;
    }
    flushSurfaces();
    if (closeLatched_ && !busy() && !closeExecuted_) {
        clearPending();
        closeExecuted_ = true;
        SessionScope dispatch(*this);
        session_.close();
    }
}

void FrameGate::leaveCall() noexcept {
    if (callDepth_ == 0) return;
    --callDepth_;
    if (callDepth_ == 0 && !busy()) {
        callDepth_ = 1;
        service();
        callDepth_ = 0;
    }
}

void FrameGate::leaveBlocking() noexcept {
    if (blockingDepth_ == 0) return;
    --blockingDepth_;
    if (blockingDepth_ == 0 && sessionCallDepth_ == 0 && callDepth_ == 0) {
        surfaceDeliveriesThisCall_ = 0;
        callDepth_ = 1;
        service();
        callDepth_ = 0;
    }
}

bool FrameGate::frame(uint64_t nowNs, uint64_t syntheticIntervalNs) noexcept {
    CallScope call(*this);
    if (busy() || closeLatched_) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    if (havePendingSurface_) flushSurfaces();
    // Surface callbacks can synchronously open a blocking scope or latch close.
    if (busy() || closeLatched_ || havePendingSurface_) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    motchi_rt_status status;
    {
        SessionScope dispatch(*this);
        status = session_.frame(nowNs, syntheticIntervalNs);
    }
    if (closeLatched_) clearPending();
    return status == MOTCHI_RT_OK || status == MOTCHI_RT_DROPPED;
}

uint8_t FrameGate::input(motchi_rt_input_event event) noexcept {
    CallScope call(*this);
    SessionScope dispatch(*this);
    return session_.input(event);
}

void FrameGate::cancel() noexcept {
    CallScope call(*this);
    SessionScope dispatch(*this);
    session_.cancel();
}

void FrameGate::close() noexcept {
    CallScope call(*this);
    closeLatched_ = true;
}

void FrameGate::pump() noexcept {
    CallScope call(*this);
    if (busy()) return;
    if (closeLatched_ && !closeExecuted_) service();
    if (busy()) return;
    {
        SessionScope dispatch(*this);
        session_.pump();
    }
}

bool FrameGate::teardownPermitted() const noexcept {
    return lifetimeStarted_ && closeExecuted_ && session_.state() == MOTCHI_RT_STATE_STOPPED &&
           callDepth_ == 0 && !busy();
}

}  // namespace motchi::host
