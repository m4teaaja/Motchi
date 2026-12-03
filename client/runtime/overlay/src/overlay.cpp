// Provenance: reference A native/src/overlay/overlay_host.cpp (SHA-256 c66d061528a82770c4ba349547d2b9fbb4afb91a87a950a244beb260d1ca22fb)
// and api.cpp (SHA-256 75aa6c7c5db66d9c7741947bed5f3b5c93d2c5b212260aa6c379bea94bef47ac), refactored (S02, GFX-02). Kept
// from A: the render thread and its wait set (stop, wake, timer, device-removed and budget events, window
// messages), the timer-armed scheduling with no idle wake-ups, the region logic (full viewport or the padded,
// 64-px quantized union of visible content), the frame path (frame-latency wait, up to three refresh passes on
// a glyph atlas reset, stale content skipped, fence-gated frame slots, one batch), ensureSurface (buffer growth
// only after a confirmed idle wait), hidden-surface retention and memory-pressure release, device loss and
// recreation, and release of GPU objects only after confirmed completion. Changed: instance-owned state, Runtime
// V1 surface/frame/stop semantics, a content-provider seam, bounded quiescence with quarantine instead of
// leaking, a bounded device-loss budget, and no development commands or fault injection.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/overlay/overlay.h"
#include "motchi/overlay/detail/wait_accounting.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <new>

#include "motchi/gfx/composition_surface.h"
#include "motchi/gfx/renderer.h"
#include "motchi/gfx/text_system.h"
#include "motchi/overlay/frame_scheduler.h"
#include "motchi/overlay/overlay_window.h"
#include "motchi/overlay/pinned_thread.h"
#include "motchi/platform/clock.h"

namespace motchi::overlay {

using core::Clock;
using gfx::WaitResult;
using Status = gfx::Renderer::Status;

namespace {

constexpr float kTextGamma = 0.82f;  // A: slight coverage boost for light-on-dark text
constexpr DWORD kFrameWaitMs = 50;   // A: previous use of a frame slot (normally already complete)
constexpr DWORD kIdleWaitMs = 1000;  // A: before resizing/releasing buffers
constexpr DWORD kPumpSliceMs = 50;   // stop waits keep pumping the window's messages at this granularity

bool released(WaitResult w) { return w == WaitResult::Completed || w == WaitResult::DeviceRemoved; }

uint64_t nowNs() { return Clock::nanoseconds(); }

// The GPU objects, destroyed together (renderer, then surface, then device) and only after their work has
// completed (A GpuStack).
struct GpuStack {
    gfx::GpuDevice device;
    gfx::CompositionSurface surface;
    gfx::Renderer renderer;

    // Once this stack leaves service, reuse the retirement fence across waits. A failed signal
    // leaves it unset: an earlier frame fence cannot cover an unfenced submission.
    WaitResult waitForRetirement(DWORD timeoutMs) {
        if (retirementFence == 0) {
            if (device.lost()) return WaitResult::DeviceRemoved;
            if (!device.signal(retirementFence)) return device.lost() ? WaitResult::DeviceRemoved : WaitResult::Failed;
        }
        return device.waitFor(retirementFence, timeoutMs);
    }

    uint64_t retirementFence = 0;
};

}  // namespace

const char* toString(TraceKind kind) {
    switch (kind) {
        case TraceKind::ThreadStarted: return "thread-started";
        case TraceKind::Ready: return "ready";
        case TraceKind::InitFailed: return "init-failed";
        case TraceKind::DeviceCreated: return "device-created";
        case TraceKind::DeviceLost: return "device-lost";
        case TraceKind::DeviceRecreated: return "device-recreated";
        case TraceKind::Disabled: return "disabled";
        case TraceKind::StopRequested: return "stop-requested";
        case TraceKind::AdmissionClosed: return "admission-closed";
        case TraceKind::RenderLoopExited: return "render-loop-exited";
        case TraceKind::ContentDetached: return "content-detached";
        case TraceKind::WindowHidden: return "window-hidden";
        case TraceKind::GpuIdleWaitBegin: return "gpu-idle-wait-begin";
        case TraceKind::GpuIdleWaitEnd: return "gpu-idle-wait-end";
        case TraceKind::GpuReleaseDeferred: return "gpu-release-deferred";
        case TraceKind::GpuReleased: return "gpu-released";
        case TraceKind::WindowDestroyed: return "window-destroyed";
        case TraceKind::ThreadExit: return "thread-exit";
        case TraceKind::Joined: return "joined";
        case TraceKind::RemovedDeviceRetired: return "removed-device-retired";
        case TraceKind::RetiredGpuReleased: return "retired-gpu-released";
    }
    return "?";
}

// ------------------------------------------------------------------------------------------------ Core

struct Overlay::Core {
    explicit Core(const OverlayOptions& o)
        : options(o), log(log::Options{o.diagnostics, o.diagnostic, o.diagnosticContext}) {
        frameInterval.store(1.0 / std::clamp(o.frameRateLimit, 15.0, 1000.0));
    }

    OverlayOptions options;
    log::Log log;
    UniqueHandle stopEvent;  // manual reset; part of every wait on the render thread
    UniqueHandle wakeEvent;  // auto reset: requests, surface changes, invalidation
    UniqueHandle timer;
    PinnedThread thread;     // dispatch thread only

    std::atomic<uint32_t> state{MOTCHI_RT_STATE_NEW};
    std::atomic<bool> started{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> frameRequested{false};
    std::atomic<bool> surfaceDirty{false};
    std::atomic<bool> readinessSent{false};
    std::atomic<bool> joined{false};
    std::atomic<double> frameInterval{1.0 / 144.0};
    std::atomic<uint64_t> stopStartNs{0};
    std::atomic<uint64_t> instanceGeneration{0};
    std::atomic<uint64_t> surfaceGeneration{0};
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<uint32_t> threadId{0};

    SRWLOCK surfaceLock = SRWLOCK_INIT;
    SurfaceSnapshot pendingSurface;   // guarded by surfaceLock
    uint64_t lastAcceptedGeneration = 0;  // dispatch thread only

    mutable SRWLOCK countersLock = SRWLOCK_INIT;
    OverlayCounters counters;

    mutable SRWLOCK traceLock = SRWLOCK_INIT;
    std::array<TraceEvent, kTraceCapacity> traceBuf{};
    size_t traceCount = 0;

    template <class F>
    void bump(F&& f) {
        AcquireSRWLockExclusive(&countersLock);
        f(counters);
        ReleaseSRWLockExclusive(&countersLock);
    }

    void trace(TraceKind kind, int32_t detail = 0) {
        AcquireSRWLockExclusive(&traceLock);
        if (traceCount < traceBuf.size()) traceBuf[traceCount++] = TraceEvent{nowNs(), GetCurrentThreadId(), kind, detail};
        ReleaseSRWLockExclusive(&traceLock);
    }

    void requestSlot() {
        const bool already = frameRequested.exchange(true, std::memory_order_acq_rel);
        bump([already](OverlayCounters& c) {
            ++c.frameRequests;
            if (already) ++c.coalescedRequests;
        });
        if (!already) SetEvent(wakeEvent.get());
    }

    void sendReadiness(motchi_rt_status st) {
        if (readinessSent.exchange(true)) return;
        if (options.readiness) options.readiness(options.readinessContext, instanceGeneration.load(), st);
    }

    void run();  // render thread
};

// ------------------------------------------------------------------------------------------------ Render

// Everything owned by the render thread. Created and destroyed on that thread.
class Render {
public:
    explicit Render(Overlay::Core& c)
        : core_(c), window_(c.options.winEventApiForTests ? &*c.options.winEventApiForTests : nullptr),
          policy_(c.options.recovery) {}

    motchi_rt_status initialize();
    void loop();
    void teardown();

private:
    void pumpMessages();
    void tick();
    void applySurface(double now);
    void syncPlacement();
    bool updateTracking(bool visible);
    bool renderFrame(double now);
    bool ensureSurface(double now, UINT w, UINT h);
    void onRenderStatus(Status status, double now);
    bool createGpu();
    bool releaseGpu(DWORD timeoutMs);
    void tryRetire();
    void startRemovedGrace();
    void releaseRetired();
    [[nodiscard]] double retireDeadline() const;
    void loseDevice(double now, const char* reason);
    void retryGpu(double now);
    void disable(double now, const char* reason, motchi_rt_status code);
    void hideOverlay(double now);
    void releaseSurface(double now, const char* reason);
    void onBudget(double now);
    void armTimer(double at);
    WaitResult waitRetirementPumping(GpuStack& stack, DWORD timeoutMs);
    void warn(motchi_rt_status code, const char* what, HRESULT hr = S_OK);

    Overlay::Core& core_;
    OverlayWindow window_;
    gfx::TextSystem text_;
    std::unique_ptr<GpuStack> gpu_;
    std::unique_ptr<GpuStack> retired_;  // left service without confirmed completion; freed once complete
    bool retiredRemoved_ = false;        // retired_ belongs to a removed device: freed after the grace period
    bool retirementOverlap_ = false;    // retain both stacks until ordered teardown
    double retiredAt_ = 0;
    FrameScheduler scheduler_;
    RecoveryPolicy policy_;
    ContentSink sink_;
    SurfaceSnapshot surface_;
    POINT origin_{};
    RectF lastRegion_;
    bool targetUsable_ = false;
    bool gpuReady_ = false;
    bool disabled_ = false;
    bool attached_ = false;
    double gpuRetryAt_ = 0, trackingRetryAt_ = 0, hiddenAt_ = 0, armedAt_ = -1, contentWakeAt_ = 0, pendingNext_ = 0;
    bool trackingRetryVisible_ = false;
    uint64_t frameIndex_ = 0;
};

void Render::warn(motchi_rt_status code, const char* what, HRESULT hr) {
    log::Context c;
    c.text(what);
    if (hr != S_OK) c.text(" hr=").hex(static_cast<uint32_t>(hr));
    core_.log.warn(MOTCHI_RT_STAGE_FRAME, code, c.view());
}

motchi_rt_status Render::initialize() {
    if (!text_.create(&core_.log)) return MOTCHI_RT_E_DEVICE_UNAVAILABLE;
    if (core_.stopRequested.load()) return MOTCHI_RT_E_STOPPING;
    if (!window_.create(core_.options.target, &core_.log))
        return IsWindow(core_.options.target) ? MOTCHI_RT_E_INTERNAL : MOTCHI_RT_E_SURFACE_MISMATCH;
    core_.hwnd.store(window_.hwnd());
    if (core_.stopRequested.load()) return MOTCHI_RT_E_STOPPING;
    if (!createGpu()) return core_.stopRequested.load() ? MOTCHI_RT_E_STOPPING : MOTCHI_RT_E_DEVICE_UNAVAILABLE;
    gpuReady_ = true;
    if (core_.stopRequested.load()) return MOTCHI_RT_E_STOPPING;
    try {
        core_.options.content->attach(text_);
    } catch (...) {
        core_.log.error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_INTERNAL, "content provider attach failed");
        return MOTCHI_RT_E_INTERNAL;
    }
    attached_ = true;
    uint32_t expected = MOTCHI_RT_STATE_INITIALIZING;
    core_.state.compare_exchange_strong(expected, MOTCHI_RT_STATE_READY);
    core_.trace(TraceKind::Ready);
    core_.log.notice(MOTCHI_RT_STAGE_INITIALIZE, "overlay ready: device, queue, fence, PSO, glyph atlas and window created on the render thread");
    SetEvent(core_.wakeEvent.get());  // apply a surface published before start
    return MOTCHI_RT_OK;
}

void Render::pumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void Render::loop() {
    while (!core_.stopRequested.load(std::memory_order_acquire)) {
        HANDLE handles[5];
        handles[detail::Stop] = core_.stopEvent.get();
        handles[detail::Request] = core_.wakeEvent.get();
        handles[detail::Timer] = core_.timer.get();
        DWORD count = detail::FirstDevice;
        DWORD removedIndex = MAXDWORD, budgetIndex = MAXDWORD;
        if (gpu_ && gpuReady_) {
            removedIndex = count;
            handles[count++] = gpu_->device.removedEvent();
            if (HANDLE b = gpu_->device.budgetEvent()) {
                budgetIndex = count;
                handles[count++] = b;
            }
        }
        const DWORD w = MsgWaitForMultipleObjectsEx(count, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        core_.bump([w, count](OverlayCounters& c) { detail::accountWait(c, w, count); });
        if (w == WAIT_OBJECT_0 + detail::Stop) break;  // stop requested
        if (w == WAIT_FAILED) {
            disable(Clock::seconds(), "render-thread wait failed", MOTCHI_RT_E_INTERNAL);
            Sleep(50);  // bounded: the stop event still ends the loop
        }
        pumpMessages();
        const uint64_t closes = window_.closeRequestsIgnored(), suppressed = window_.showsSuppressed();
        core_.bump([closes, suppressed](OverlayCounters& c) {
            c.closeRequestsIgnored = closes;
            c.showsSuppressed = suppressed;
        });
        if (core_.stopRequested.load(std::memory_order_acquire)) break;
        const double now = Clock::seconds();
        if (removedIndex != MAXDWORD && w == WAIT_OBJECT_0 + removedIndex) loseDevice(now, "device removed");
        else if (budgetIndex != MAXDWORD && w == WAIT_OBJECT_0 + budgetIndex) onBudget(now);
        tick();
    }
}

void Render::tick() {
    const double now = Clock::seconds();
    if (retired_ && !retirementOverlap_) tryRetire();
    if (core_.surfaceDirty.exchange(false, std::memory_order_acq_rel)) applySurface(now);
    if (core_.frameRequested.exchange(false, std::memory_order_acq_rel)) scheduler_.request();
    scheduler_.setInterval(core_.frameInterval.load());
    if (contentWakeAt_ > 0 && now + FrameScheduler::kSlack >= contentWakeAt_) {
        contentWakeAt_ = 0;
        scheduler_.request();
    }

    double wake = 0;
    auto consider = [&wake](double t) {
        if (t > 0 && (wake == 0 || t < wake)) wake = t;
    };
    auto applyTracking = [&] {
        if (!updateTracking(window_.shown())) consider(trackingRetryAt_);
    };

    if (!disabled_ && (window_.destroyedExternally() || !window_.targetAlive()))
        disable(now, "target or overlay window destroyed before stop (host must stop before destroying the surface)",
                MOTCHI_RT_E_SURFACE_MISMATCH);
    if (!disabled_ && !gpuReady_) {
        if (gpuRetryAt_ > 0 && now >= gpuRetryAt_) retryGpu(now);
        consider(gpuRetryAt_);
    }
    if (hiddenAt_ > 0) {
        const double at = hiddenAt_ + core_.options.surfaceRetainSeconds;
        if (now >= at) releaseSurface(now, "inactive");
        else consider(at);
    }
    if (retired_ && !retirementOverlap_) consider(retiredRemoved_ ? retireDeadline() : now + 0.05);
    if (disabled_) {
        scheduler_.reset();
        applyTracking();
        armTimer(wake);
        return;
    }
    if (window_.takeTargetChanged()) syncPlacement();

    if (targetUsable_ && gpuReady_) {
        if (scheduler_.due(now)) {
            pendingNext_ = 0;
            bool stale = false;
            if (renderFrame(now)) {
                scheduler_.presented(now);
                stale = pendingNext_ < 0;
                if (stale || (pendingNext_ > 0 && pendingNext_ <= now + FrameScheduler::kSlack)) scheduler_.request();
                else if (pendingNext_ > 0) contentWakeAt_ = contentWakeAt_ > 0 ? std::min(contentWakeAt_, pendingNext_) : pendingNext_;
            }
        }
        consider(scheduler_.wakeAt());
        consider(contentWakeAt_);
    } else {
        hideOverlay(now);  // wait for a usable surface generation
    }
    applyTracking();
    armTimer(wake);
}

void Render::applySurface(double now) {
    SurfaceSnapshot s;
    AcquireSRWLockShared(&core_.surfaceLock);
    s = core_.pendingSurface;
    ReleaseSRWLockShared(&core_.surfaceLock);
    surface_ = s;
    POINT o{};
    if (window_.clientOrigin(o)) origin_ = o;
    targetUsable_ = s.usable() && window_.targetAlive();
    core_.bump([](OverlayCounters& c) { ++c.surfaceGenerations; });
    if (attached_) {
        try {
            core_.options.content->surfaceChanged(s);
        } catch (...) {
            core_.bump([](OverlayCounters& c) { ++c.providerErrors; });
        }
    }
    if (!targetUsable_) hideOverlay(now);
    scheduler_.request();  // a new generation always repaints: no stale content survives a resize or DPI change
}

void Render::syncPlacement() {
    POINT o{};
    if (!window_.clientOrigin(o)) return;
    const bool moved = o.x != origin_.x || o.y != origin_.y;
    origin_ = o;
    if (moved && window_.shown()) {
        const RectF g = lastRegion_;
        window_.place(RECT{origin_.x + LONG(g.x), origin_.y + LONG(g.y), origin_.x + LONG(g.right()),
                           origin_.y + LONG(g.bottom())});
    }
}

bool Render::updateTracking(bool visible) {
    const double now = Clock::seconds();
    if (trackingRetryAt_ > 0 && trackingRetryVisible_ == visible && now < trackingRetryAt_) return false;
    if (trackingRetryAt_ > 0 && trackingRetryVisible_ != visible) {
        // A visibility transition supersedes the old request; a failure below starts a new full deadline.
        trackingRetryAt_ = 0;
    }
    if (!window_.setTracking(visible)) {
        // Start after the OS call, so a slow tick or transition cannot consume the retry interval.
        trackingRetryAt_ = Clock::seconds() + 0.25;
        trackingRetryVisible_ = visible;
        return false;
    }
    trackingRetryAt_ = 0;
    if (window_.takeTargetChanged()) syncPlacement();
    return true;
}

bool Render::ensureSurface(double now, UINT w, UINT h) {
    GpuStack& g = *gpu_;
    if (!g.surface.valid()) {
        g.surface.setLog(&core_.log);
        if (g.surface.create(g.device, window_.hwnd(), w, h)) {
            core_.bump([](OverlayCounters& c) { ++c.surfaceCreates; });
            return true;
        }
        onRenderStatus(g.device.lost() ? Status::DeviceLost : Status::SurfaceLost, now);
        return false;
    }
    if (!g.surface.fits(w, h)) {
        // Growing reallocates the buffers: in-flight frames must have finished with them.
        switch (g.device.waitIdle(kIdleWaitMs, core_.stopEvent.get())) {
            case WaitResult::Completed: break;
            case WaitResult::DeviceRemoved: onRenderStatus(Status::DeviceLost, now); return false;
            default: onRenderStatus(Status::Busy, now); return false;
        }
        const UINT cw = std::max(w, g.surface.capacityWidth()), ch = std::max(h, g.surface.capacityHeight());
        if (!g.surface.resizeBuffers(cw, ch)) {  // destroys the surface on failure
            onRenderStatus(g.device.lost() ? Status::DeviceLost : Status::SurfaceLost, now);
            return false;
        }
        core_.bump([](OverlayCounters& c) { ++c.surfaceResizes; });
    }
    if (!g.surface.setContentSize(w, h)) {
        onRenderStatus(Status::SurfaceLost, now);
        return false;
    }
    return true;
}

bool Render::renderFrame(double now) {
    GpuStack& g = *gpu_;
    // Wait for a free frame slot *before* sampling content: lowest latency, and the CPU time below measures
    // work only, not display pacing. Stopping cancels it.
    if (g.surface.valid() && window_.shown())
        if (HANDLE waitable = g.surface.frameLatencyWaitable()) {
            HANDLE handles[2] = {waitable, core_.stopEvent.get()};
            WaitForMultipleObjects(2, handles, FALSE, 50);
        }
    if (core_.stopRequested.load(std::memory_order_acquire)) return false;
    now = Clock::seconds();
    const int64_t t0 = Clock::ticks();

    // Coordinates are mapped once per frame from the current generation's snapshot.
    const FrameContext ctx{&surface_, surface_.viewport(), surface_.dpiScale(), now, frameIndex_, &text_};
    ContentStatus cs;
    for (int pass = 0; pass < 3; ++pass) {
        const uint32_t gen = text_.generation();
        sink_.clear();
        try {
            cs = core_.options.content->build(ctx, sink_);
        } catch (...) {
            core_.bump([](OverlayCounters& c) { ++c.providerErrors; });
            core_.log.warnEvery("overlay-provider", 30.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_INTERNAL,
                                "content provider build failed");
            onRenderStatus(Status::Error, now);
            return false;
        }
        if (pass > 0) core_.bump([](OverlayCounters& c) { ++c.providerPasses; });
        if (text_.generation() == gen) break;  // glyph atlas was reset: providers rebuild stale geometry
    }
    const Vec2 vp = surface_.viewport();

    // Render target region: full viewport with the GUI open, otherwise just the HUD content.
    RectF region;
    if (sink_.fullViewport()) {
        region = {0, 0, vp.x, vp.y};
    } else {
        for (size_t i = 0; i < sink_.size(); ++i)
            if (!sink_.at(i).list->empty()) region = region.unite(sink_.at(i).bounds);
        if (!region.empty()) {
            constexpr float q = 64;
            region = RectF::ltrb(std::floor((region.x - 16) / q) * q, std::floor((region.y - 16) / q) * q,
                                 std::ceil((region.right() + 16) / q) * q, std::ceil((region.bottom() + 16) / q) * q)
                         .intersect(RectF{0, 0, vp.x, vp.y});
        }
    }
    core_.bump([this](OverlayCounters& c) {
        ++c.renders;
        c.sinkDrops = sink_.dropped();
    });
    if (region.empty()) {
        hideOverlay(now);
        pendingNext_ = cs.nextFrameAt;
        return true;  // nothing to show: the request is satisfied
    }
    const UINT w = static_cast<UINT>(region.w), h = static_cast<UINT>(region.h);
    if (!ensureSurface(now, w, h)) return false;

    // Entries whose glyphs reference an older atlas (reset more often than the passes absorbed) are skipped;
    // the provider redraws them next frame.
    const uint32_t gen = text_.generation();
    size_t total = 0;
    bool skippedStale = false;
    for (size_t i = 0; i < sink_.size(); ++i) {
        const ContentSink::Entry& e = sink_.at(i);
        if (e.atlasGeneration != 0 && e.atlasGeneration != gen) {
            skippedStale = true;
            continue;
        }
        total += e.list->size();
    }
    total = std::min(total, gfx::Renderer::kMaxInstances);

    Status status = g.renderer.beginFrame(g.device, kFrameWaitMs, core_.stopEvent.get());
    if (status != Status::Ok) {
        onRenderStatus(status, now);
        return false;
    }
    gfx::GpuInstance* dst = g.renderer.mapInstances(total);
    if (!dst) {
        onRenderStatus(Status::OutOfMemory, now);
        return false;
    }
    size_t written = 0;
    for (size_t i = 0; i < sink_.size(); ++i) {
        const ContentSink::Entry& e = sink_.at(i);
        if (e.atlasGeneration != 0 && e.atlasGeneration != gen) continue;
        const size_t n = e.list->size();
        if (written + n > total) break;  // beyond kMaxInstances: later entries are dropped this frame
        e.list->emitTo(dst + written, e.offset, e.opacity);
        written += n;
    }
    bool uploaded = false;
    status = g.renderer.endFrame(g.device, g.surface, written, Vec2{region.x, region.y}, text_.atlas(), kTextGamma,
                                 uploaded);
    if (uploaded) text_.markAtlasUploaded();
    if (status != Status::Ok) {
        onRenderStatus(status, now);
        return false;
    }
    policy_.onFrameOk();
    lastRegion_ = region;
    window_.place(RECT{origin_.x + LONG(region.x), origin_.y + LONG(region.y), origin_.x + LONG(region.right()),
                       origin_.y + LONG(region.bottom())});
    if (hiddenAt_ > 0) {
        hiddenAt_ = 0;
        g.device.watchBudget(false);
    }
    ++frameIndex_;
    const double cpuMs = Clock::ticksToMs(Clock::ticks() - t0);
    const gfx::FrameTimings& tm = g.renderer.timings();
    const gfx::GpuDeviceStats& ds = g.device.stats();
    const uint64_t bytes = g.renderer.allocatedBytes() + g.surface.bufferBytes();
    const UINT capW = g.surface.capacityWidth(), capH = g.surface.capacityHeight();
    core_.bump([&](OverlayCounters& c) {
        ++c.presents;
        c.lastDrawCalls = tm.drawCalls;
        c.lastInstances = tm.instances;
        c.lastGpuMs = tm.gpuMs;
        c.lastCpuMs = cpuMs;
        c.maxCpuMs = std::max(c.maxCpuMs, cpuMs);
        c.gpuBlockingWaits = ds.blockingWaits;
        c.gpuWaitTimeouts = ds.timeouts;
        c.overlayGpuBytes = bytes;
        c.surfaceCapacityWidth = capW;
        c.surfaceCapacityHeight = capH;
        if (skippedStale) ++c.staleEntriesSkipped;
    });
    pendingNext_ = skippedStale ? -1.0 : cs.nextFrameAt;
    return true;
}

// Every renderer status has a defined reaction; none of them reuses or releases resources the GPU may still be
// using (A onRenderStatus, decisions in RecoveryPolicy).
void Render::onRenderStatus(Status status, double now) {
    const gfx::GpuDeviceStats ds = gpu_ ? gpu_->device.stats() : gfx::GpuDeviceStats{};
    core_.bump([status, ds](OverlayCounters& c) {
        c.gpuBlockingWaits = ds.blockingWaits;
        c.gpuWaitTimeouts = ds.timeouts;
        if (status == Status::Busy) ++c.busySkips;
        else if (status == Status::OutOfMemory) ++c.outOfMemory;
        else if (status == Status::Error || status == Status::SurfaceLost) ++c.renderErrors;
    });
    const RecoveryPolicy::Decision d = policy_.onFrameStatus(status, now);
    if (d.warnStall) {
        core_.bump([](OverlayCounters& c) { ++c.gpuStallWarnings; });
        core_.log.warnEvery("gpu-stall", 30.0, MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_BUSY,
                            "GPU has not finished overlay work for more than 5 s; still waiting");
    }
    if (status == Status::OutOfMemory || status == Status::Error)
        core_.log.warnEvery("frame-failure", 30.0, MOTCHI_RT_STAGE_FRAME,
                            status == Status::OutOfMemory ? MOTCHI_RT_E_OUT_OF_MEMORY : MOTCHI_RT_E_INTERNAL,
                            status == Status::OutOfMemory ? "overlay frame failed: out of memory"
                                                          : "overlay frame failed: error");
    switch (d.action) {
        case RecoveryPolicy::Action::Retry: scheduler_.retryAt(d.at); return;
        case RecoveryPolicy::Action::RecreateSurfaceThenRetry: {
            // Recreated on the next frame, once the GPU no longer uses the old buffers.
            if (gpu_ && gpu_->surface.valid()) {
                const WaitResult w = gpu_->device.waitIdle(kIdleWaitMs, core_.stopEvent.get());
                if (w == WaitResult::DeviceRemoved) {
                    loseDevice(now, "device removed");
                    return;
                }
                if (w != WaitResult::Completed) {
                    scheduler_.retryAt(now + 0.05);
                    return;
                }
                window_.hide();
                gpu_->surface.destroy();
            }
            core_.bump([](OverlayCounters& c) { ++c.surfaceRecreations; });
            scheduler_.retryAt(d.at);
            return;
        }
        case RecoveryPolicy::Action::LoseDevice:
            loseDevice(now, status == Status::DeviceLost ? "device removed or reset" : "repeated frame failures");
            return;
        case RecoveryPolicy::Action::Disable:
            disable(now, "bounded GPU recovery exhausted", MOTCHI_RT_E_DEVICE_UNAVAILABLE);
            return;
    }
}

bool Render::createGpu() {
    // Initialization starts empty, and retryGpu releases the previous retired stack before creating a replacement.
    assert(!gpu_ && !retired_);
    if (gpu_ || retired_) return false;
    if (core_.stopRequested.load(std::memory_order_acquire)) return false;
    std::unique_ptr<GpuStack> g(new (std::nothrow) GpuStack());
    if (!g) return false;
    g->device.setLog(&core_.log);
    g->renderer.setLog(&core_.log);
    g->surface.setLog(&core_.log);
    if (!g->device.create(core_.options.debugLayer, core_.options.target, core_.options.adapter) ||
        !g->renderer.create(g->device, gfx::TextSystem::kAtlasSize)) {
        core_.log.error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "GPU initialisation failed");
        return false;  // nothing was submitted: destroying `g` here is safe
    }
    if (core_.stopRequested.load(std::memory_order_acquire)) return false;  // unpublished, no GPU work
    gpu_ = std::move(g);
    const bool sw = gpu_->device.adapterIsSoftware(), drives = gpu_->device.adapterDrivesWindowMonitor();
    core_.bump([sw, drives](OverlayCounters& c) {
        ++c.deviceCreates;
        c.adapterSoftware = sw;
        c.adapterDrivesTargetMonitor = drives;
    });
    core_.trace(TraceKind::DeviceCreated);
    if (core_.options.gpuObserver) core_.options.gpuObserver->deviceCreated(gpu_->device.device(), gpu_->device.queue());
    return true;
}

// Takes the GPU objects out of service. They are destroyed only once their work is confirmed complete (or the
// device was removed); otherwise they are kept alive in retired_ and freed later by tryRetire().
bool Render::releaseGpu(DWORD timeoutMs) {
    if (!gpu_) return true;
    gpu_->device.watchBudget(false);
    if (core_.options.gpuObserver) core_.options.gpuObserver->deviceReleasing();
    const WaitResult w = gpu_->waitForRetirement(timeoutMs);
    if (w == WaitResult::Completed) {
        gpu_.reset();
        return true;
    }
    if (retired_) {
        // Preserve both owners. Teardown separately confirms retirement for each stack.
        retirementOverlap_ = true;
        core_.bump([](OverlayCounters& c) { ++c.gpuRetirementOverlaps; });
        warn(MOTCHI_RT_E_INTERNAL, "GPU retirement overlap; both stacks retained for teardown");
        disable(Clock::seconds(), "GPU retirement overlap", MOTCHI_RT_E_INTERNAL);
        return false;
    }
    retired_ = std::move(gpu_);
    if (w == WaitResult::DeviceRemoved)
        startRemovedGrace();
    else
        warn(MOTCHI_RT_E_DEADLINE_EXCEEDED, "GPU did not finish; its objects are kept alive until it does");
    return false;
}

void Render::startRemovedGrace() {
    // The removal sentinel can arrive while the driver still uses the submitted resources.
    core_.trace(TraceKind::RemovedDeviceRetired);
    retiredAt_ = Clock::seconds();
    retiredRemoved_ = true;
    core_.bump([](OverlayCounters& c) { ++c.removedDeviceRetirements; });
}

void Render::releaseRetired() {
    if (!retired_) return;
    retired_.reset();
    retiredRemoved_ = false;
    core_.trace(TraceKind::RetiredGpuReleased);
}

double Render::retireDeadline() const {
    return retiredAt_ + static_cast<double>(core_.options.removedDeviceRetireMs) / 1000.0;
}

void Render::tryRetire() {
    if (!retired_) return;
    if (retiredRemoved_) {
        if (Clock::seconds() >= retireDeadline()) releaseRetired();
        return;
    }
    const WaitResult w = retired_->waitForRetirement(0);
    if (w == WaitResult::DeviceRemoved) startRemovedGrace();
    else if (w == WaitResult::Completed) releaseRetired();
}

void Render::loseDevice(double now, const char* reason) {
    if (!gpu_) return;
    const HRESULT why = gpu_->device.removedReason();
    core_.trace(TraceKind::DeviceLost, static_cast<int32_t>(why));
    {
        log::Context c;
        c.text("GPU recovery: ").text(reason).text(" (reason ").hex(static_cast<uint32_t>(why)).text(")");
        core_.log.warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_DEVICE_UNAVAILABLE, c.view());
    }
    core_.bump([](OverlayCounters& c) { ++c.deviceLosses; });
    window_.hide();
    hiddenAt_ = 0;
    releaseGpu(core_.options.teardownWaitMs);
    gpuReady_ = false;
    if (disabled_) return;
    const RecoveryPolicy::Decision d = policy_.onDeviceLost(now);
    if (d.action == RecoveryPolicy::Action::Disable) {
        disable(now, "GPU device lost repeatedly; recovery budget exhausted", MOTCHI_RT_E_DEVICE_UNAVAILABLE);
        return;
    }
    gpuRetryAt_ = d.at > 0 ? d.at : now;
    // D3D12 devices are per-adapter singletons: a new device can be created only once the retired objects of
    // the removed one are released.
    if (retired_ && retiredRemoved_) gpuRetryAt_ = std::max(gpuRetryAt_, retireDeadline());
    scheduler_.request();  // render again as soon as a device exists
    SetEvent(core_.wakeEvent.get());
}

void Render::retryGpu(double now) {
    if (core_.stopRequested.load(std::memory_order_acquire)) return;
    if (retired_) {
        tryRetire();
        if (retired_) {  // still retiring: recreate once it is released (not counted as an attempt)
            gpuRetryAt_ = retiredRemoved_ ? std::max(now, retireDeadline()) : now + 0.05;
            return;
        }
    }
    core_.bump([](OverlayCounters& c) { ++c.deviceRecoveryAttempts; });
    if (createGpu()) {
        gpuReady_ = true;
        gpuRetryAt_ = 0;
        policy_.onRecreated();
        core_.trace(TraceKind::DeviceRecreated);
        core_.log.notice(MOTCHI_RT_STAGE_FRAME, "GPU device recreated");
        scheduler_.request();
        return;
    }
    if (core_.stopRequested.load(std::memory_order_acquire)) return;
    core_.bump([](OverlayCounters& c) { ++c.deviceRecoveryFailures; });
    const RecoveryPolicy::Decision d = policy_.onRecreateFailed(now);
    if (d.action == RecoveryPolicy::Action::Disable) {
        gpuRetryAt_ = 0;
        disable(now, "GPU recovery failed; overlay disabled", MOTCHI_RT_E_DEVICE_UNAVAILABLE);
        return;
    }
    gpuRetryAt_ = d.at;
}

void Render::disable(double /*now*/, const char* reason, motchi_rt_status code) {
    if (disabled_ && (!gpu_ || retirementOverlap_)) return;
    const bool first = !disabled_;
    disabled_ = true;
    if (first) {
        core_.trace(TraceKind::Disabled, code);
        core_.log.error(MOTCHI_RT_STAGE_FRAME, code, reason);
    }
    window_.hide();
    updateTracking(false);
    scheduler_.reset();
    hiddenAt_ = 0;
    gpuRetryAt_ = 0;
    if (!retirementOverlap_) releaseGpu(core_.options.teardownWaitMs);
    gpuReady_ = false;
    uint32_t s = core_.state.load();
    while ((s == MOTCHI_RT_STATE_READY || s == MOTCHI_RT_STATE_INITIALIZING) &&
           !core_.state.compare_exchange_weak(s, MOTCHI_RT_STATE_FAILED)) {
    }
    core_.bump([](OverlayCounters& c) { c.disabled = true; });
}

void Render::hideOverlay(double now) {
    if (!window_.shown()) return;
    window_.hide();
    core_.bump([](OverlayCounters& c) { ++c.hides; });
    // Rendering stops immediately; the swap chain is kept for a fast reopen and released after the retention
    // period of inactivity, or at once under video-memory pressure.
    if (gpu_ && gpu_->surface.valid()) {
        hiddenAt_ = now;
        gpu_->device.watchBudget(true);
    }
}

void Render::releaseSurface(double now, const char* reason) {
    hiddenAt_ = 0;
    if (!gpu_ || !gpu_->surface.valid()) return;
    switch (gpu_->device.waitIdle(kIdleWaitMs, core_.stopEvent.get())) {
        case WaitResult::Completed: break;
        case WaitResult::DeviceRemoved:
            loseDevice(now, "device removed while releasing the swap chain");
            return;
        default:
            hiddenAt_ = now - core_.options.surfaceRetainSeconds + 1.0;  // still in use: try again in a second
            return;
    }
    gpu_->device.watchBudget(false);
    gpu_->surface.destroy();
    core_.bump([](OverlayCounters& c) {
        ++c.surfaceReleases;
        c.surfaceCapacityWidth = c.surfaceCapacityHeight = 0;
    });
    log::Context c;
    c.text("swap chain released (").text(reason).text(")");
    core_.log.debug(MOTCHI_RT_STAGE_FRAME, c.view());
}

void Render::onBudget(double now) {
    if (!gpu_ || window_.shown() || !gpu_->surface.valid()) return;
    const uint64_t usage = gpu_->device.processLocalMemoryUsage(), budget = gpu_->device.processLocalMemoryBudget();
    if (budget > 0 && usage > budget - budget / 20) releaseSurface(now, "video memory pressure");
}

void Render::armTimer(double at) {
    if (at == armedAt_) return;
    armedAt_ = at;
    if (at <= 0) {
        CancelWaitableTimer(core_.timer.get());
        return;
    }
    LARGE_INTEGER due;
    const double delta = std::max(0.0, at - Clock::seconds());
    due.QuadPart = -std::max<LONGLONG>(1, static_cast<LONGLONG>(delta * 1e7));
    SetWaitableTimer(core_.timer.get(), &due, 0, nullptr, nullptr, FALSE);
}

WaitResult Render::waitRetirementPumping(GpuStack& stack, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        const DWORD left = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
        const WaitResult w = stack.waitForRetirement(std::min(left, kPumpSliceMs));
        if (w == WaitResult::Failed) {
            // A rejected signal or a fence-wait error gives no proof about in-flight work.
            MsgWaitForMultipleObjects(0, nullptr, FALSE, std::min(left, kPumpSliceMs), QS_ALLINPUT);
            pumpMessages();
        }
        if (w != WaitResult::Timeout) return w;
        pumpMessages();  // a host thread sending to the owned window must never wait on a stuck GPU
        if (left <= kPumpSliceMs && timeoutMs != INFINITE) return WaitResult::Timeout;
    }
}

// Stop: content detached, window hidden, bounded GPU idle wait, release of every device object on this
// thread, window destroyed. If the GPU does not confirm completion, nothing is freed: the thread keeps
// waiting (and pumping) until it does, and the instance reports QUARANTINED meanwhile.
void Render::teardown() {
    core_.trace(TraceKind::RenderLoopExited);
    if (attached_) {
        try {
            core_.options.content->detach();
        } catch (...) {
        }
        attached_ = false;
        core_.trace(TraceKind::ContentDetached);
    }
    window_.setTracking(false);
    window_.hide();
    core_.trace(TraceKind::WindowHidden);
    armTimer(0);

    core_.trace(TraceKind::GpuIdleWaitBegin);
    WaitResult w = WaitResult::Completed;
    if (gpu_) {
        gpu_->device.watchBudget(false);
        if (!retirementOverlap_ && core_.options.gpuObserver) core_.options.gpuObserver->deviceReleasing();
        w = waitRetirementPumping(*gpu_, core_.options.teardownWaitMs);
    }
    WaitResult wr = WaitResult::Completed;
    if (retired_) {
        wr = retiredRemoved_ ? WaitResult::DeviceRemoved
                             : waitRetirementPumping(*retired_, core_.options.teardownWaitMs);
    }
    const WaitResult reported = !released(w) ? w : wr;
    core_.trace(TraceKind::GpuIdleWaitEnd, static_cast<int32_t>(reported));
    if (!released(w) || !released(wr)) {
        core_.trace(TraceKind::GpuReleaseDeferred, static_cast<int32_t>(reported));
        core_.log.error(MOTCHI_RT_STAGE_STOP, MOTCHI_RT_E_QUIESCENCE_TIMEOUT,
                        "GPU work not confirmed complete; device objects kept alive until it is (quarantine)");
        // Never free in-use GPU resources: wait for completion or device removal, in bounded slices.
        while (!released(w)) {
            core_.bump([](OverlayCounters& c) { ++c.quarantineWaits; });
            w = waitRetirementPumping(*gpu_, kPumpSliceMs);
        }
        while (!released(wr)) {
            core_.bump([](OverlayCounters& c) { ++c.quarantineWaits; });
            wr = waitRetirementPumping(*retired_, kPumpSliceMs);
        }
    }
    // Removed devices are freed only after the retirement grace (bounded by removedDeviceRetireMs), as in
    // releaseGpu(); the thread keeps pumping messages meanwhile.
    double graceUntil = 0;
    const double grace = static_cast<double>(core_.options.removedDeviceRetireMs) / 1000.0;
    if (gpu_ && w == WaitResult::DeviceRemoved) graceUntil = Clock::seconds() + grace;
    if (retired_ && wr == WaitResult::DeviceRemoved) {
        if (!retiredRemoved_) startRemovedGrace();
        graceUntil = std::max(graceUntil, retireDeadline());
    }
    for (double t = Clock::seconds(); t < graceUntil; t = Clock::seconds()) {
        const DWORD ms = static_cast<DWORD>(std::min(50.0, (graceUntil - t) * 1000.0)) + 1;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, ms, QS_ALLINPUT);
        pumpMessages();
    }
    const bool hadGpu = gpu_ || retired_;
    gpu_.reset();  // renderer, swap chain + composition target, device: released on the owning thread
    releaseRetired();
    gpuReady_ = false;
    core_.trace(TraceKind::GpuReleased, hadGpu ? 1 : 0);
    {
        log::Context c;
        c.text("GPU resources released (teardown; idle wait: ").text(gfx::toString(reported)).text(")");
        core_.log.notice(MOTCHI_RT_STAGE_STOP, c.view());
    }
    window_.destroy();
    core_.hwnd.store(nullptr);
    core_.trace(TraceKind::WindowDestroyed);
    core_.log.notice(MOTCHI_RT_STAGE_STOP, "overlay window destroyed");
}

void Overlay::Core::run() {
    threadId.store(GetCurrentThreadId());
    trace(TraceKind::ThreadStarted);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::unique_ptr<Render> r(new (std::nothrow) Render(*this));
    motchi_rt_status st = MOTCHI_RT_E_OUT_OF_MEMORY;
    if (r) {
        try {
            st = r->initialize();
        } catch (...) {
            st = MOTCHI_RT_E_INTERNAL;
        }
    }
    if (st != MOTCHI_RT_OK) {
        trace(TraceKind::InitFailed, st);
        log.error(MOTCHI_RT_STAGE_INITIALIZE, st, "overlay initialisation failed");
        uint32_t s = MOTCHI_RT_STATE_INITIALIZING;
        state.compare_exchange_strong(s, MOTCHI_RT_STATE_FAILED);
    }
    sendReadiness(st);
    if (st == MOTCHI_RT_OK) {
        try {
            r->loop();
        } catch (...) {
            // Never unwind past GPU objects: fall through to the ordered teardown instead.
            log.error(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_INTERNAL, "render loop failed; stopping rendering");
            uint32_t s = MOTCHI_RT_STATE_READY;
            state.compare_exchange_strong(s, MOTCHI_RT_STATE_FAILED);
        }
    }
    if (r) r->teardown();
    r.reset();  // text system and remaining render-thread state
    if (stopRequested.load()) state.store(MOTCHI_RT_STATE_STOPPED);
    trace(TraceKind::ThreadExit);
    log.notice(MOTCHI_RT_STAGE_STOP, "overlay thread exit");
    if (stopRequested.load() && options.stopProgress)
        options.stopProgress(options.stopProgressContext, instanceGeneration.load());
}

// ------------------------------------------------------------------------------------------------ Overlay

Overlay::Overlay(std::shared_ptr<Core> core) : core_(std::move(core)) {}

motchi_rt_status Overlay::create(const OverlayOptions& options, std::unique_ptr<Overlay>& out) {
    if (!options.content) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (!options.target || !IsWindow(options.target)) return MOTCHI_RT_E_SURFACE_MISMATCH;
    if (!(options.frameRateLimit > 0) || options.surfaceRetainSeconds < 0 || options.teardownWaitMs == 0 ||
        options.quiescenceTimeoutMs == 0)
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    std::shared_ptr<Core> core;
    try {
        core = std::make_shared<Core>(options);
    } catch (...) {
        return MOTCHI_RT_E_OUT_OF_MEMORY;
    }
    core->stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    core->wakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    core->timer.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    if (!core->timer) core->timer.reset(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
    if (!core->stopEvent || !core->wakeEvent || !core->timer) return MOTCHI_RT_E_OUT_OF_MEMORY;
    std::unique_ptr<Overlay> o(new (std::nothrow) Overlay(std::move(core)));
    if (!o) return MOTCHI_RT_E_OUT_OF_MEMORY;
    out = std::move(o);
    return MOTCHI_RT_OK;
}

Overlay::~Overlay() {
    if (!core_ || !core_->started.load() || destroyPermitted()) return;
    // A host must stop and observe quiescence before destroying. As a last resort: stop and wait (bounded);
    // a thread that is still running keeps its own reference to the shared state and its module pinned.
    requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN);
    (void)core_->thread.join(core_->options.teardownWaitMs + core_->options.quiescenceTimeoutMs);
}

motchi_rt_status Overlay::start(uint64_t instanceGeneration) {
    Core& c = *core_;
    if (c.stopRequested.load()) return MOTCHI_RT_E_STOPPING;
    if (c.started.load()) return MOTCHI_RT_E_WRONG_STATE;
    if (instanceGeneration == 0) return MOTCHI_RT_E_INVALID_ARGUMENT;
    c.instanceGeneration.store(instanceGeneration);
    c.log.setInstanceGeneration(instanceGeneration);
    c.state.store(MOTCHI_RT_STATE_INITIALIZING);
    std::shared_ptr<Core> self = core_;
    c.thread = PinnedThread::start([self] { self->run(); }, "motchi-overlay");
    if (!c.thread.valid()) {
        c.state.store(MOTCHI_RT_STATE_NEW);
        return MOTCHI_RT_E_OUT_OF_MEMORY;
    }
    c.started.store(true);
    return MOTCHI_RT_PENDING;
}

motchi_rt_status Overlay::surfaceChanged(const motchi_rt_surface_info* info) {
    Core& c = *core_;
    if (c.stopRequested.load(std::memory_order_acquire)) return MOTCHI_RT_E_STOPPING;
    SurfaceSnapshot s;
    const motchi_rt_status st = SurfaceSnapshot::fromInfo(
        info, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(c.options.target)), c.lastAcceptedGeneration, s);
    if (st != MOTCHI_RT_OK) {
        if (st == MOTCHI_RT_E_STALE_GENERATION) c.bump([](OverlayCounters& k) { ++k.staleRequests; });
        return st;
    }
    c.lastAcceptedGeneration = s.generation;
    AcquireSRWLockExclusive(&c.surfaceLock);
    c.pendingSurface = s;
    ReleaseSRWLockExclusive(&c.surfaceLock);
    c.surfaceGeneration.store(s.generation, std::memory_order_release);
    c.surfaceDirty.store(true, std::memory_order_release);
    SetEvent(c.wakeEvent.get());
    return MOTCHI_RT_OK;
}

motchi_rt_status Overlay::requestFrame(uint64_t surfaceGeneration) {
    Core& c = *core_;
    if (c.stopRequested.load(std::memory_order_acquire)) return MOTCHI_RT_E_STOPPING;
    if (surfaceGeneration == 0 || surfaceGeneration != c.surfaceGeneration.load(std::memory_order_acquire)) {
        c.bump([](OverlayCounters& k) { ++k.staleRequests; });
        return MOTCHI_RT_E_STALE_GENERATION;
    }
    c.requestSlot();
    return MOTCHI_RT_OK;
}

void Overlay::invalidate() noexcept {
    if (core_->stopRequested.load(std::memory_order_acquire)) return;
    core_->requestSlot();
}

void Overlay::setFrameRateLimit(double fps) noexcept {
    if (!(fps > 0)) return;
    core_->frameInterval.store(1.0 / std::clamp(fps, 15.0, 1000.0));
    SetEvent(core_->wakeEvent.get());
}

motchi_rt_status Overlay::requestStop(uint32_t reason) noexcept {
    Core& c = *core_;
    if (c.stopRequested.exchange(true, std::memory_order_acq_rel)) return MOTCHI_RT_OK;  // same terminal result
    c.stopStartNs.store(nowNs());
    c.trace(TraceKind::StopRequested, static_cast<int32_t>(reason));
    // Admission is closed by the flag above: later event calls return STOPPING and invalidations are ignored.
    c.trace(TraceKind::AdmissionClosed);
    {
        log::Context k;
        k.text("stop requested (reason ").number(reason).text(")");
        c.log.notice(MOTCHI_RT_STAGE_STOP, k.view());
    }
    c.state.store(c.started.load() ? MOTCHI_RT_STATE_STOPPING : MOTCHI_RT_STATE_STOPPED);
    SetEvent(c.stopEvent.get());
    return MOTCHI_RT_OK;
}

motchi_rt_status Overlay::pollStop(motchi_rt_stop_status* status) {
    if (!status) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (status->struct_size < MOTCHI_RT_STOP_STATUS_SIZE_V1_0) return MOTCHI_RT_E_BUFFER_TOO_SMALL;
    Core& c = *core_;
    auto write = [status](uint32_t state, motchi_rt_status result, uint64_t elapsedMs) {
        status->struct_size = MOTCHI_RT_STOP_STATUS_SIZE_V1_0;
        status->state = state;
        status->result = result;
        status->reserved0 = 0;
        status->elapsed_ms = elapsedMs;
    };
    if (!c.stopRequested.load()) {
        write(c.state.load(), MOTCHI_RT_E_WRONG_STATE, 0);
        return MOTCHI_RT_E_WRONG_STATE;
    }
    const uint64_t start = c.stopStartNs.load();
    const uint64_t now = nowNs();
    const uint64_t elapsedMs = now > start ? (now - start) / 1000000u : 0;
    if (!c.started.load() || c.thread.exited()) {
        if (!c.joined.exchange(true)) c.trace(TraceKind::Joined);
        c.state.store(MOTCHI_RT_STATE_STOPPED);
        write(MOTCHI_RT_STATE_STOPPED, MOTCHI_RT_OK, elapsedMs);
        return MOTCHI_RT_OK;
    }
    if (elapsedMs >= c.options.quiescenceTimeoutMs) {
        write(MOTCHI_RT_STATE_QUARANTINED, MOTCHI_RT_E_QUIESCENCE_TIMEOUT, elapsedMs);
        return MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    }
    write(MOTCHI_RT_STATE_STOPPING, MOTCHI_RT_PENDING, elapsedMs);
    return MOTCHI_RT_PENDING;
}

bool Overlay::destroyPermitted() const noexcept {
    const Core& c = *core_;
    return c.stopRequested.load() && (!c.started.load() || c.thread.exited());
}

uint32_t Overlay::state() const noexcept {
    const Core& c = *core_;
    const uint32_t s = c.state.load();
    if (s == MOTCHI_RT_STATE_STOPPING && c.started.load() && !c.thread.exited()) {
        const uint64_t start = c.stopStartNs.load(), now = nowNs();
        if (now > start && (now - start) / 1000000u >= c.options.quiescenceTimeoutMs) return MOTCHI_RT_STATE_QUARANTINED;
    }
    return s;
}

OverlayCounters Overlay::counters() const noexcept {
    const Core& c = *core_;
    AcquireSRWLockShared(&c.countersLock);
    OverlayCounters k = c.counters;
    ReleaseSRWLockShared(&c.countersLock);
    k.state = state();
    return k;
}

size_t Overlay::trace(TraceEvent* out, size_t max) const noexcept {
    const Core& c = *core_;
    AcquireSRWLockShared(&c.traceLock);
    const size_t n = std::min(max, c.traceCount);
    std::copy_n(c.traceBuf.begin(), n, out);
    ReleaseSRWLockShared(&c.traceLock);
    return n;
}

size_t Overlay::diagnostics(log::Record* out, size_t max) const noexcept { return core_->log.recent(out, max); }

uint64_t Overlay::currentSurfaceGeneration() const noexcept { return core_->surfaceGeneration.load(); }

HWND Overlay::window() const noexcept { return core_->hwnd.load(); }

uint32_t Overlay::renderThreadId() const noexcept { return core_->threadId.load(); }

}  // namespace motchi::overlay
