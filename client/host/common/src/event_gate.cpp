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

// A fact that shows loss. A 0x0 framebuffer is unknown and is not a loss.
bool lost(const SurfaceFacts& facts) noexcept {
    return !facts.focused || !facts.visible || facts.minimized;
}
}  // namespace

FrameGate::FrameGate(const motchi_rt_api_v1& api, WindowPort& window, uint64_t approvedWindow) noexcept
    : window_(window), approvedWindow_(approvedWindow), session_(api, window) {}

FrameGate::CallScope::CallScope(FrameGate& gate) noexcept : gate_(gate) { ++gate_.callDepth_; }
FrameGate::CallScope::~CallScope() noexcept { --gate_.callDepth_; }
FrameGate::SessionScope::SessionScope(FrameGate& gate) noexcept : gate_(gate) { ++gate_.sessionCallDepth_; }
FrameGate::SessionScope::~SessionScope() noexcept {
    --gate_.sessionCallDepth_;
    gate_.idleTransition();
}

FrameGate::BlockingScope::BlockingScope(FrameGate& gate) noexcept : gate_(&gate) { ++gate_->blockingDepth_; }
FrameGate::BlockingScope::~BlockingScope() noexcept {
    if (gate_) {
        --gate_->blockingDepth_;
        gate_->idleTransition();
    }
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

motchi_rt_status FrameGate::start(std::string_view root, uint32_t readyTimeoutMs) noexcept {
    if (busy() || callDepth_ != 0 || settling_ || closeLatched_) return MOTCHI_RT_E_REENTRANT;
    const uint32_t currentState = session_.state();
    if (currentState == MOTCHI_RT_STATE_STOPPING || currentState == MOTCHI_RT_STATE_QUARANTINED)
        return MOTCHI_RT_E_BUSY;
    if (currentState != MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_E_WRONG_STATE;
    if (approvedWindow_ == 0) return MOTCHI_RT_E_INVALID_ARGUMENT;

    CallScope call(*this);
    // Pending facts and the published record never cross lifetimes.
    havePendingSurface_ = false;
    havePublishedSurface_ = false;
    lifetimeStarted_ = true;
    SessionScope dispatch(*this);
    return session_.start(approvedWindow_, root, readyTimeoutMs);
}

SurfaceResult FrameGate::surface(const SurfaceFacts& facts) noexcept {
    motchi_rt_surface_info checked{};
    if (!validate(facts, checked)) {
        return facts.window != approvedWindow_ ? SurfaceResult::RestartRequired : SurfaceResult::Rejected;
    }
    if (closeLatched_) return SurfaceResult::Rejected;
    CallScope call(*this);
    // Newest wins.
    pendingSurface_ = facts;
    havePendingSurface_ = true;
    surfaceResult_ = SurfaceResult::Deferred;
    if (busy() || settling_) {
        if (busy() && lost(facts)) {
            SessionScope dispatch(*this);
            session_.cancel();
        }
        return SurfaceResult::Deferred;
    }
    settle();
    return surfaceResult_;
}

bool FrameGate::frame(uint64_t nowNs, uint64_t syntheticIntervalNs) noexcept {
    CallScope call(*this);
    if (busy() || closeLatched_ || havePendingSurface_) {
        if (droppedFrames_ != UINT64_MAX) ++droppedFrames_;
        return false;
    }
    motchi_rt_status status;
    {
        SessionScope dispatch(*this);
        status = session_.frame(nowNs, syntheticIntervalNs);
    }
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
    idleTransition();
}

void FrameGate::pump() noexcept {
    // The wake is consumed here. A busy gate delivers nothing until it goes idle.
    CallScope call(*this);
    if (!busy() && !settling_) settle();
}

void FrameGate::deliver(const SurfaceFacts& facts) noexcept {
    motchi_rt_surface_info next{};
    if (!validate(facts, next)) {
        surfaceStatus_ = MOTCHI_RT_E_INVALID_ARGUMENT;
        surfaceResult_ = SurfaceResult::Rejected;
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
    if (surfaceStatus_ == MOTCHI_RT_OK) {
        publishedSurface_ = next;
        publishedRuntimeGeneration_ = session_.runtimeGeneration();
        havePublishedSurface_ = true;
        surfaceResult_ = SurfaceResult::Published;
    } else {
        surfaceResult_ = SurfaceResult::Rejected;
    }
}

void FrameGate::idleTransition() noexcept {
    if (!busy() && !settling_ && (havePendingSurface_ || closeLatched_)) settle();
}

void FrameGate::settle() noexcept {
    // While settling, nested transitions do not re-enter; their facts wait for the wake below.
    settling_ = true;
    if (closeLatched_) {
        closeLatched_ = false;
        havePendingSurface_ = false;
        SessionScope dispatch(*this);
        session_.close();
    } else if (havePendingSurface_) {
        havePendingSurface_ = false;
        const SurfaceFacts next = pendingSurface_;
        deliver(next);
    }
    if (!busy()) {
        SessionScope dispatch(*this);
        session_.pump();
    }
    settling_ = false;
    // Posted, never run here. A busy gate consumes it in pump() and settles at scope exit.
    if (havePendingSurface_ || closeLatched_) window_.wakeDispatch();
}

bool FrameGate::teardownPermitted() const noexcept {
    return lifetimeStarted_ && session_.state() == MOTCHI_RT_STATE_STOPPED && callDepth_ == 0 && !busy() &&
           !settling_;
}

}  // namespace motchi::host
