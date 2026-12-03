// Provenance: reference A native/src/overlay/overlay_host.h (SHA-256 5414d8c9b74dd221d9136d254d83985d99cdf7a4e48a2d7d0476209ea3ad0035)
// and api.h (SHA-256 dff3e74c70dac4e356fd9b675017131b565324ec6fe2fcdc63c9ae4620690935), refactored (S02, GFX-02):
// one instance per Overlay object (no process globals or singletons), Runtime V1 surface/frame/stop semantics,
// a content-provider seam instead of the ClickGUI/model/persistence glue, bounded quiescence with
// quarantine, and no development commands. The render thread, its wait set, the frame scheduler, the GPU
// recovery policy and the retire-before-free rules are A's.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "motchi/core/log.h"
#include "motchi/gfx/gpu_device.h"
#include "motchi/overlay/content.h"
#include "motchi/overlay/detail/win_event_api.h"
#include "motchi/overlay/recovery_policy.h"
#include "motchi/platform/win32.h"
#include "motchi/runtime_v1.h"

namespace motchi::overlay {

// Optional observer of the render thread's D3D12 device lifetime. Product composition leaves it null; tests
// use it to obtain the device and queue for real fault injection (RemoveDevice, queue waits). Called on the
// render thread; deviceReleasing() precedes the release, so an observer must drop its references there.
class GpuLifecycleObserver {
public:
    virtual ~GpuLifecycleObserver() = default;
    virtual void deviceCreated(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept = 0;
    virtual void deviceReleasing() noexcept = 0;
};

using ReadinessFn = void (*)(void* context, uint64_t instanceGeneration, motchi_rt_status status);
using StopProgressFn = void (*)(void* context, uint64_t instanceGeneration);

struct OverlayOptions {
    HWND target = nullptr;                // approved surface (Runtime V1 create_info.surface_handle)
    ContentProvider* content = nullptr;   // required; must outlive quiescence
    gfx::AdapterPolicy adapter = gfx::AdapterPolicy::Hardware;
    bool debugLayer = false;
    bool diagnostics = false;             // debug/info diagnostics (quiet by default)
    motchi_rt_diagnostic_fn diagnostic = nullptr;  // host sink; valid until quiescence
    void* diagnosticContext = nullptr;
    ReadinessFn readiness = nullptr;      // reported exactly once, from the render thread
    void* readinessContext = nullptr;
    StopProgressFn stopProgress = nullptr;  // optional wake-up hint once quiescent
    void* stopProgressContext = nullptr;
    double frameRateLimit = 144.0;          // A default fpsLimit (overlay redraw cap, never game FPS)
    double surfaceRetainSeconds = 30.0;     // A kSurfaceRetain: hidden swap chain kept for a fast reopen
    uint32_t teardownWaitMs = 2000;         // A kTeardownWaitMs: first bounded GPU idle wait in stop
    // Objects of a removed device are kept this long before they are freed: D3D12 reports removal by completing
    // fences at once, which does not prove that work submitted before the removal has stopped (WARP was observed
    // to still execute it). Also delays the recreation, because devices are per-adapter singletons.
    uint32_t removedDeviceRetireMs = 1000;
    uint32_t quiescenceTimeoutMs = MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS;
    RecoveryLimits recovery;
    GpuLifecycleObserver* gpuObserver = nullptr;
    // Narrow test seam for deterministic WinEvent lifecycle tests. Product instances leave this empty.
    std::optional<detail::WinEventApi> winEventApiForTests;
};

// Lifecycle trace (bounded). Teardown events are recorded in the order they happen.
enum class TraceKind : uint32_t {
    ThreadStarted = 1,
    Ready,
    InitFailed,
    DeviceCreated,
    DeviceLost,
    DeviceRecreated,
    Disabled,
    StopRequested,
    AdmissionClosed,
    RenderLoopExited,
    ContentDetached,
    WindowHidden,
    GpuIdleWaitBegin,
    GpuIdleWaitEnd,       // detail: gfx::WaitResult of the bounded wait
    GpuReleaseDeferred,   // GPU work not confirmed complete: resources kept alive (quarantine)
    GpuReleased,          // device objects released on the render thread
    WindowDestroyed,
    ThreadExit,
    Joined,               // observed by pollStop on the dispatch thread
    RemovedDeviceRetired,
    RetiredGpuReleased,
};
const char* toString(TraceKind kind);

struct TraceEvent {
    uint64_t timeNs = 0;  // QPC-derived monotonic nanoseconds
    uint32_t threadId = 0;
    TraceKind kind = TraceKind::ThreadStarted;
    int32_t detail = 0;
};

// Snapshot of the overlay's counters (monotonic unless noted). Q15 evidence: renders and presents per
// settled interval, wake-ups, coalesced requests, bounded recovery attempts.
struct OverlayCounters {
    uint64_t wakeups = 0;            // every MsgWaitForMultipleObjectsEx return
    uint64_t selfWakeups = 0;        // wait handles (stop, request, timer and optional DXGI events)
    uint64_t messageWakeups = 0;     // message-queue returns; each pump may dispatch multiple messages
    uint64_t schedulerWakeups = 0;   // request and timer returns, a subset of selfWakeups
    uint64_t renders = 0;            // frames built (content build() rounds that reached the renderer)
    uint64_t presents = 0;           // frames presented
    uint64_t frameRequests = 0;      // request_frame/invalidate calls accepted
    uint64_t coalescedRequests = 0;  // requests that found a slot already invalidated
    uint64_t staleRequests = 0;      // request_frame with a non-current generation (dropped)
    uint64_t surfaceGenerations = 0; // surface generations applied on the render thread
    uint64_t busySkips = 0;          // frames deferred because the GPU had not finished
    uint64_t gpuStallWarnings = 0;
    uint64_t surfaceCreates = 0;
    uint64_t surfaceResizes = 0;     // buffer growth after a confirmed idle wait
    uint64_t surfaceReleases = 0;    // hidden swap chain released (inactivity, memory pressure)
    uint64_t surfaceRecreations = 0; // swap chain destroyed after a presentation failure
    uint64_t deviceCreates = 0;
    uint64_t deviceLosses = 0;
    uint64_t deviceRecoveryAttempts = 0;
    uint64_t deviceRecoveryFailures = 0;
    uint64_t outOfMemory = 0;        // frames that failed with Renderer::Status::OutOfMemory
    uint64_t renderErrors = 0;       // Error and SurfaceLost statuses
    uint64_t providerErrors = 0;     // build() threw
    uint64_t providerPasses = 0;     // extra build() rounds after a glyph atlas reset
    uint64_t staleEntriesSkipped = 0;
    uint64_t sinkDrops = 0;
    uint64_t hides = 0;
    uint64_t closeRequestsIgnored = 0;
    uint64_t showsSuppressed = 0;
    uint64_t gpuBlockingWaits = 0;   // fence waits that blocked (current device)
    uint64_t gpuWaitTimeouts = 0;
    uint64_t quarantineWaits = 0;    // 50 ms rounds waited for stuck GPU work during stop
    uint64_t removedDeviceRetirements = 0;  // removed-device stacks kept for the grace period before release
    uint64_t gpuRetirementOverlaps = 0;     // overlapping retirements that disabled the overlay
    uint32_t lastDrawCalls = 0;
    uint32_t lastInstances = 0;
    double lastGpuMs = 0;
    double lastCpuMs = 0;
    double maxCpuMs = 0;
    uint64_t overlayGpuBytes = 0;    // renderer allocations + swap chain buffers (current)
    uint32_t state = 0;              // MOTCHI_RT_STATE_*
    bool disabled = false;           // bounded recovery exhausted or target lost
    bool adapterSoftware = false;
    bool adapterDrivesTargetMonitor = false;
    uint32_t surfaceCapacityWidth = 0, surfaceCapacityHeight = 0;
};

// The instance-owned overlay: one render thread that owns the D3D12 device, composition surface, renderer,
// text system and overlay window, draws what the ContentProvider supplies, and stops with confirmed GPU
// retirement. Thread affinity (Runtime V1): create/start/surfaceChanged/requestFrame/pollStop and the
// destructor on the host dispatch thread; invalidate, setFrameRateLimit, requestStop and the read-only
// accessors on any thread. Nothing here blocks on rendering except the destructor of a non-quiescent instance
// (bounded).
class Overlay {
public:
    static constexpr size_t kTraceCapacity = 128;

    // Validates the options; the instance is inactive (NEW) until start().
    static motchi_rt_status create(const OverlayOptions& options, std::unique_ptr<Overlay>& out);
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    // Starts the render thread for `instanceGeneration` and returns MOTCHI_RT_PENDING; readiness is reported
    // once through OverlayOptions::readiness, never from inside start().
    motchi_rt_status start(uint64_t instanceGeneration);
    // Publishes a host surface generation (validated with the Runtime V1 reference rules against the
    // approved target). Coordinates are mapped from the newest generation once per frame.
    motchi_rt_status surfaceChanged(const motchi_rt_surface_info* info);
    // Invalidates at most one render slot for the current surface generation; never blocks on the GPU.
    motchi_rt_status requestFrame(uint64_t surfaceGeneration);
    // Content invalidation (any thread): same slot as requestFrame, without the generation check.
    void invalidate() noexcept;
    void setFrameRateLimit(double fps) noexcept;
    // Closes admission and starts the stop (any thread, idempotent).
    motchi_rt_status requestStop(uint32_t reason) noexcept;
    // PENDING while stopping, OK once quiescent (STOPPED), QUIESCENCE_TIMEOUT after the deadline
    // (QUARANTINED); a quarantined instance reports OK once its GPU work drains.
    motchi_rt_status pollStop(motchi_rt_stop_status* status);
    // True only after a completed stop: the thread has exited and every GPU object is released.
    [[nodiscard]] bool destroyPermitted() const noexcept;

    [[nodiscard]] uint32_t state() const noexcept;
    [[nodiscard]] OverlayCounters counters() const noexcept;
    size_t trace(TraceEvent* out, size_t max) const noexcept;
    size_t diagnostics(log::Record* out, size_t max) const noexcept;
    [[nodiscard]] uint64_t currentSurfaceGeneration() const noexcept;
    // The overlay window (render-thread owned; for identity checks only). Null before readiness.
    [[nodiscard]] HWND window() const noexcept;
    // Thread id of the render thread (0 before start).
    [[nodiscard]] uint32_t renderThreadId() const noexcept;

    struct Core;

private:
    explicit Overlay(std::shared_ptr<Core> core);
    std::shared_ptr<Core> core_;
};

}  // namespace motchi::overlay
