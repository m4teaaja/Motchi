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
FrameGate::CallScope::~CallScope() noexcept {
    if (--gate_.callDepth_ == 0) gate_.leftOutermostCall();
}
FrameGate::SessionScope::SessionScope(FrameGate& gate) noexcept : gate_(gate) { ++gate_.sessionCallDepth_; }
FrameGate::SessionScope::~SessionScope() noexcept { --gate_.sessionCallDepth_; }

FrameGate::BlockingScope::BlockingScope(FrameGate& gate) noexcept : gate_(&gate) { ++gate_->blockingDepth_; }
FrameGate::BlockingScope::~BlockingScope() noexcept {
    if (gate_) {
        --gate_->blockingDepth_;
        // Always settles when idle: the scope may have swallowed a posted wake.
        if (!gate_->busy() && !gate_->settling_) (void)gate_->settle();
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
    CallScope call(*this);
    const bool wasBusy = busy();
    const bool accepted = !closeLatched_;
    if (accepted) {
        // Newest wins. Stored before cancel(), whose callbacks may report a newer fact.
        pendingSurface_ = facts;
        havePendingSurface_ = true;
        surfaceResult_ = SurfaceResult::Deferred;
    }
    // A loss reaches Session even while a close is latched, so capture is not held until it runs.
    if (wasBusy && lost(facts)) {
        SessionScope dispatch(*this);
        session_.cancel();
    }
    if (!accepted) return SurfaceResult::Rejected;
    if (wasBusy || busy() || settling_) return SurfaceResult::Deferred;
    return settle();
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
}

void FrameGate::pump() noexcept {
    // The wake is consumed here. A busy gate delivers nothing until it goes idle.
    CallScope call(*this);
    wakePosted_ = false;
    // A wake swallowed by a busy gate is owed: the scope end or the outermost return replays it.
    if (busy() || settling_) wakeOwed_ = true;
    else (void)settle();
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

// Three triggers only: an explicit idle entry (surface, pump), the end of a blocking
// scope, and a latched close when the outermost gate call returns. A Session call that
// returns inside input, cancel or frame never delivers a surface by itself.
void FrameGate::leftOutermostCall() noexcept {
    if (busy() || settling_) return;
    if (closeLatched_) (void)settle();
    else if (havePendingSurface_ || wakeOwed_) postWake();
}

void FrameGate::postWake() noexcept {
    if (wakePosted_) return;
    wakePosted_ = true;
    // Posted, never run here.
    window_.wakeDispatch();
}

void FrameGate::runLatchedClose() noexcept {
    if (!closeLatched_ || busy()) return;
    closeLatched_ = false;
    havePendingSurface_ = false;
    SessionScope dispatch(*this);
    session_.close();
}

SurfaceResult FrameGate::settle() noexcept {
    // While settling, nested transitions do not re-enter; their facts wait for the wake below.
    settling_ = true;
    SurfaceResult delivered = SurfaceResult::Deferred;
    if (closeLatched_) {
        runLatchedClose();
    } else if (havePendingSurface_) {
        havePendingSurface_ = false;
        const SurfaceFacts next = pendingSurface_;
        deliver(next);
        delivered = surfaceResult_;
    }
    // Close has priority over the trailing pump, also when the delivery or the pump asked for it.
    runLatchedClose();
    if (!busy()) {
        wakeOwed_ = false;
        SessionScope dispatch(*this);
        session_.pump();
    }
    runLatchedClose();
    settling_ = false;
    if (havePendingSurface_ || closeLatched_ || wakeOwed_) postWake();
    return delivered;
}
bool FrameGate::teardownPermitted() const noexcept {
    return lifetimeStarted_ && session_.state() == MOTCHI_RT_STATE_STOPPED && callDepth_ == 0 && !busy() &&
           !settling_;
}

}  // namespace motchi::host
