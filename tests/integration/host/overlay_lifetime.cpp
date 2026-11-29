// OD-09 regression: rendering content remains attached to one overlay instance while its
// configuration-interface state changes. Test-only; no product instrumentation is added.
#include "../gfx/gfx_harness.h"
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>

using namespace motchi;
using namespace motchi::gfxtest;

namespace {
BOOL CALLBACK collectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto* monitors = reinterpret_cast<std::vector<HMONITOR>*>(data);
    monitors->push_back(monitor);
    return TRUE;
}

class DiagnosticContent final : public overlay::ContentProvider {
public:
    struct BuildMark { uint32_t state = 0; uint64_t generation = 0, frameIndex = 0, serial = 0; };
    void setGuiState(uint32_t state) noexcept { guiState_.store(state); }
    void attach(gfx::TextSystem&) override { ++attachCalls_; }
    void surfaceChanged(const overlay::SurfaceSnapshot& s) override {
        { std::lock_guard lock(mutex_); lastSurface_ = s; }
        ++surfaceChanges_;
    }
    overlay::ContentStatus build(const overlay::FrameContext& ctx, overlay::ContentSink& sink) override {
        const uint64_t serial = ++builds_;
        const uint32_t state = guiState_.load();
        list_.clear();
        if (state == 1) {
            list_.rect(RectF{0, 0, ctx.viewport.x, ctx.viewport.y}, Color::rgb(0x000000, 0x30));
            list_.rect(RectF{40, 40, 240, 100}, Color::rgb(0xD02040, 0xE0), 8);
            sink.requestFullViewport();
            sink.add(list_, RectF{0, 0, ctx.viewport.x, ctx.viewport.y});
        } else {
            // Every state has a distinct colored marker/footprint; the burst cannot pass by
            // merely producing an unrelated present from an earlier state.
            const uint32_t color = 0x204080u + state * 0x010307u;
            const float x = 12.0f + float(state * 3);
            list_.rect(RectF{x, 12, 180, 40}, Color::rgb(color, 0xFF), 6);
            sink.add(list_, RectF{x, 12, 180, 40});
        }
        {
            std::lock_guard lock(mutex_);
            lastBuild_ = BuildMark{state, ctx.surface->generation, ctx.frameIndex, serial};
        }
        return {};
    }
    void detach() noexcept override { ++detachCalls_; }
    uint64_t builds() const noexcept { return builds_.load(); }
    uint64_t attachCalls() const noexcept { return attachCalls_.load(); }
    uint64_t detachCalls() const noexcept { return detachCalls_.load(); }
    uint64_t surfaceChanges() const noexcept { return surfaceChanges_.load(); }
    BuildMark lastBuild() const { std::lock_guard lock(mutex_); return lastBuild_; }
    overlay::SurfaceSnapshot lastSurface() const { std::lock_guard lock(mutex_); return lastSurface_; }

private:
    std::atomic<uint32_t> guiState_{0};
    std::atomic<uint64_t> builds_{0}, surfaceChanges_{0}, attachCalls_{0}, detachCalls_{0};
    mutable std::mutex mutex_;
    overlay::SurfaceSnapshot lastSurface_{};
    BuildMark lastBuild_{};
    gfx::DrawList list_;
};

// The S02 HostWindow::run helper posts a stack callback and ignores timeout. This owned helper
// retains posted work until completion; if it cannot prove completion, terminate this isolated
// test process before callback backing or the overlay's borrowed objects can be destroyed.
void failStopProcess(const char* reason) noexcept {
    std::fprintf(stderr, "FATAL isolated overlay test: %s; terminating with callback backing retained\n", reason);
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 124);
    std::abort();
}

void runOwnedOnHost(HostWindow& host, std::function<void()> fn) {
    static std::mutex backingMutex;
    static std::vector<std::unique_ptr<std::function<void()>>> postedBacking;
    struct Completion {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };
    auto completion = std::make_shared<Completion>();
    auto task = std::make_unique<std::function<void()>>([fn = std::move(fn), completion] {
        fn();
        { std::lock_guard lock(completion->mutex); completion->done = true; }
        completion->cv.notify_one();
    });
    auto* posted = task.get();
    // HostWindow's S02 dispatcher returns from the callback after it signals completion. Keep
    // this callable backing until process exit so the caller cannot free it during that return.
    { std::lock_guard lock(backingMutex); postedBacking.push_back(std::move(task)); }
    constexpr UINT kHarnessRun = WM_APP + 17;
    if (!PostThreadMessageW(host.threadId(), kHarnessRun, 0, reinterpret_cast<LPARAM>(posted)))
        failStopProcess("PostThreadMessageW submission failed");
    std::unique_lock lock(completion->mutex);
    if (!completion->cv.wait_for(lock, std::chrono::seconds(10), [&] { return completion->done; }))
        failStopProcess("host callback completion timed out");
}

struct Fixture {
    Fixture() : host(800, 500) {
        gfx::GpuDevice probe;
        if (!probe.create(false, host.hwnd(), args().adapter))
            skipBlocked(args().adapter == gfx::AdapterPolicy::Warp ? "WARP adapter unavailable"
                                                                    : "hardware adapter unavailable (gpu-hw)");
        options.target = host.hwnd();
        options.content = &content;
        options.adapter = args().adapter;
        options.gpuObserver = &gpu;
        options.readiness = &Readiness::fn;
        options.readinessContext = &ready;
        REQUIRE(overlay::Overlay::create(options, instance) == MOTCHI_RT_OK);
        if (instance->start(1) != MOTCHI_RT_PENDING)
            failStopProcess("overlay start failed after instance creation; callback backing retained");
        if (!waitUntil([&] { return ready.calls == 1; }, 15000))
            failStopProcess("overlay readiness timed out; callback backing retained");
        if (ready.status != MOTCHI_RT_OK)
            failStopProcess("overlay readiness failed; callback backing retained");
    }

    ~Fixture() { stop(); }

    motchi_rt_status publish(bool visible, bool focused, bool minimized, uint32_t dpi = 96) {
        motchi_rt_surface_info s = host.surface(++surface, focused, dpi);
        if (!visible) s.flags &= ~MOTCHI_RT_SURFACE_VISIBLE;
        if (minimized) {
            s.flags |= MOTCHI_RT_SURFACE_MINIMIZED;
            s.client_width = s.client_height = s.framebuffer_width = s.framebuffer_height = 0;
        }
        lastPublished = s;
        return instance->surfaceChanged(&s);
    }

    overlay::SurfaceSnapshot transition(bool visible, bool focused, bool minimized, uint32_t dpi = 96,
                                        bool synthetic = false) {
        const auto before = instance->counters();
        const uint64_t buildsBefore = content.builds();
        const bool overlayWasVisible = instance->window() && IsWindowVisible(instance->window()) != FALSE;
        REQUIRE(publish(visible, focused, minimized, dpi) == MOTCHI_RT_OK);
        REQUIRE(waitUntil([&] { return content.surfaceChanges() >= surface; }, 3000));
        const auto snapshot = content.lastSurface();
        CHECK(snapshot.generation == surface);
        CHECK(snapshot.generation == lastPublished.generation);
        CHECK(snapshot.flags == lastPublished.flags);
        CHECK(snapshot.clientWidth == lastPublished.client_width);
        CHECK(snapshot.clientHeight == lastPublished.client_height);
        CHECK(snapshot.framebufferWidth == lastPublished.framebuffer_width);
        CHECK(snapshot.framebufferHeight == lastPublished.framebuffer_height);
        CHECK(snapshot.dpiX == lastPublished.dpi_x && snapshot.dpiY == lastPublished.dpi_y);
        CHECK(snapshot.visible() == visible);
        CHECK(snapshot.focused() == focused);
        CHECK(snapshot.minimized() == minimized);
        CHECK(snapshot.dpiX == dpi && snapshot.dpiY == dpi);
        if (minimized) CHECK(snapshot.clientWidth == 0 && snapshot.clientHeight == 0);
        if (!synthetic && visible && !minimized) {
            RECT rc{};
            CHECK(GetClientRect(host.hwnd(), &rc) != FALSE);
            CHECK(snapshot.clientWidth == static_cast<uint32_t>(rc.right - rc.left));
            CHECK(snapshot.clientHeight == static_cast<uint32_t>(rc.bottom - rc.top));
            CHECK(snapshot.framebufferWidth == snapshot.clientWidth);
            CHECK(snapshot.framebufferHeight == snapshot.clientHeight);
        }
        if (visible && focused && !minimized) {
            REQUIRE(waitUntil([&] {
                const auto mark = content.lastBuild();
                return mark.serial > buildsBefore && mark.generation == surface &&
                       instance->counters().presents > mark.frameIndex;
            }, 3000));
            CHECK(instance->counters().hides == before.hides);
        } else {
            REQUIRE(waitUntil([&] { return instance->window() &&
                                            IsWindowVisible(instance->window()) == FALSE; }, 3000));
            if (overlayWasVisible) CHECK(instance->counters().hides > before.hides);
        }
        return snapshot;
    }

    void stop() {
        if (!instance) return;
        if (instance->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) != MOTCHI_RT_OK)
            failStopProcess("overlay stop request failed; callback backing retained");
        motchi_rt_stop_status status{};
        const bool quiescent = waitUntil([&] {
            status.struct_size = sizeof(status);
            return instance->pollStop(&status) == MOTCHI_RT_OK;
        }, 15000);
        if (!quiescent) failStopProcess("overlay stop timed out; callback backing retained");
        if (!instance->destroyPermitted()) failStopProcess("overlay stop acknowledged without destroy permission");
        CHECK(content.attachCalls() == 1 && content.detachCalls() == 1);
        CHECK(gpu.created() == 1 && gpu.releasing() == 1);
        CHECK(!IsWindow(instance->window()));
        std::array<overlay::TraceEvent, overlay::Overlay::kTraceCapacity> events{};
        const size_t count = instance->trace(events.data(), events.size());
        const auto destroyed = std::count_if(events.begin(), events.begin() + static_cast<ptrdiff_t>(count),
            [](const overlay::TraceEvent& event) { return event.kind == overlay::TraceKind::WindowDestroyed; });
        CHECK(destroyed == 1);
        std::printf("OD-09 shutdown observed content_attach=%llu content_detach=%llu gpu_created=%d gpu_release=%d "
                    "overlay_window_destroy=%llu\n",
                    static_cast<unsigned long long>(content.attachCalls()),
                    static_cast<unsigned long long>(content.detachCalls()), gpu.created(), gpu.releasing(),
                    static_cast<unsigned long long>(destroyed));
        instance.reset();
    }

    HostWindow host;
    DiagnosticContent content;
    TestGpuObserver gpu;
    Readiness ready;
    overlay::OverlayOptions options;
    std::unique_ptr<overlay::Overlay> instance;
    motchi_rt_surface_info lastPublished{};
    uint64_t surface = 0;
};

TEST_CASE("overlay-lifetime") {
    Fixture f;
    REQUIRE(f.publish(true, true, false) == MOTCHI_RT_OK);
    REQUIRE(waitUntil([&] { return f.instance->counters().presents >= 1; }, 5000));
    const HWND overlayWindow = f.instance->window();
    REQUIRE(overlayWindow && IsWindow(overlayWindow));
    const uint64_t originalGeneration = f.instance->currentSurfaceGeneration();
    const auto initial = f.instance->counters();
    REQUIRE(initial.deviceCreates == 1 && initial.surfaceCreates == 1);

    // Confirmed closed/open presentations each carry a distinct marker and footprint.
    std::mutex stateMutex;
    auto waitPresentedState = [&](uint32_t state) {
        std::lock_guard stateLock(stateMutex);
        const uint64_t buildsBefore = f.content.builds();
        f.content.setGuiState(state);
        f.instance->invalidate();
        if (!waitUntil([&] {
            const auto mark = f.content.lastBuild();
            return mark.serial > buildsBefore && mark.state == state && mark.generation == f.surface &&
                   f.instance->counters().presents > mark.frameIndex;
        }, 3000)) failStopProcess("acknowledged GUI state presentation timed out");
    };
    waitPresentedState(0);
    waitPresentedState(1);

    // A 200-state invalidation burst runs interleaved with acknowledged GUI open/close pairs.
    // Coalescing may combine burst states, but no state may replace the overlay/GPU/surface.
    PROCESS_MEMORY_COUNTERS_EX memoryBefore{};
    memoryBefore.cb = sizeof(memoryBefore);
    REQUIRE(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memoryBefore),
                                 sizeof(memoryBefore)) != FALSE);
    const auto beforeCycles = f.instance->counters();
    std::thread burst([&] {
        for (uint32_t cycle = 0; cycle < 200; ++cycle) {
            std::lock_guard stateLock(stateMutex);
            f.content.setGuiState(2 + cycle);
            f.instance->invalidate();
        }
    });
    for (int pair = 0; pair < 5; ++pair) {
        waitPresentedState(0);
        waitPresentedState(1);
    }
    burst.join();
    waitPresentedState(201);
    const auto afterCycles = f.instance->counters();
    CHECK(afterCycles.deviceCreates == 1);
    CHECK(afterCycles.deviceLosses == 0);
    CHECK(afterCycles.surfaceCreates == 1);
    CHECK(afterCycles.surfaceRecreations == 0);
    CHECK(afterCycles.surfaceGenerations == beforeCycles.surfaceGenerations);
    CHECK(f.instance->currentSurfaceGeneration() == originalGeneration);
    CHECK(f.instance->window() == overlayWindow && IsWindow(overlayWindow));
    CHECK(f.gpu.created() == 1);
    CHECK(afterCycles.presents > beforeCycles.presents);
    CHECK(afterCycles.frameRequests >= beforeCycles.frameRequests);
    CHECK(afterCycles.frameRequests - beforeCycles.frameRequests <= 220);
    CHECK(afterCycles.coalescedRequests <= beforeCycles.coalescedRequests + 220);
    CHECK(f.content.builds() >= afterCycles.renders);
    PROCESS_MEMORY_COUNTERS_EX memoryAfterBurst{};
    memoryAfterBurst.cb = sizeof(memoryAfterBurst);
    REQUIRE(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memoryAfterBurst),
                                 sizeof(memoryAfterBurst)) != FALSE);
    CHECK(memoryAfterBurst.PrivateUsage <= memoryBefore.PrivateUsage + 32ull * 1024 * 1024);
    const SIZE_T burstPrivateGrowth = memoryAfterBurst.PrivateUsage > memoryBefore.PrivateUsage
        ? memoryAfterBurst.PrivateUsage - memoryBefore.PrivateUsage : 0;

    // Host-like screen changes: focus loss, hidden/minimize, restore, resize, DPI, and a
    // borderless-fullscreen style/extent transition. Surface changes are host facts only.
    auto generation = f.surface;
    f.transition(true, false, false, 96, true); // focus is a synthetic host fact
    f.transition(false, false, false, 96, true); // visibility is synthetic
    f.transition(false, false, true, 96, true); // minimize is synthetic; host HWND stays intact
    f.transition(true, true, false);
    runOwnedOnHost(f.host, [&] {
        RECT r{0, 0, 1024, 640};
        CHECK(AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0) != FALSE);
        CHECK(SetWindowPos(f.host.hwnd(), nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    });
    f.transition(true, true, false);
    f.transition(true, true, false, 144, true); // DPI is synthetic; no physical monitor migration claimed
    runOwnedOnHost(f.host, [&] {
        const LONG style = GetWindowLongW(f.host.hwnd(), GWL_STYLE);
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR prior = SetWindowLongPtrW(f.host.hwnd(), GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        CHECK(prior != 0 || GetLastError() == ERROR_SUCCESS);
        CHECK(SetWindowPos(f.host.hwnd(), HWND_TOP, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                           SWP_FRAMECHANGED | SWP_NOACTIVATE) != FALSE);
    });
    f.transition(true, true, false);
    RECT fullscreen{};
    CHECK(GetWindowRect(f.host.hwnd(), &fullscreen) != FALSE);
    CHECK((GetWindowLongPtrW(f.host.hwnd(), GWL_STYLE) & WS_POPUP) != 0);
    CHECK(fullscreen.right - fullscreen.left == GetSystemMetrics(SM_CXSCREEN));
    CHECK(fullscreen.bottom - fullscreen.top == GetSystemMetrics(SM_CYSCREEN));
    CHECK(f.surface >= generation + 7);
    CHECK(f.instance->counters().surfaceGenerations >= initial.surfaceGenerations + 7);
    CHECK(f.instance->window() == overlayWindow);
    CHECK(f.instance->counters().deviceCreates == 1);
    CHECK(f.instance->counters().deviceLosses == 0);

    std::vector<HMONITOR> monitors;
    CHECK(EnumDisplayMonitors(nullptr, nullptr, &collectMonitor, reinterpret_cast<LPARAM>(&monitors)) != FALSE);
    if (monitors.size() >= 2) {
        MONITORINFO info{sizeof(info)};
        CHECK(GetMonitorInfoW(monitors[1], &info) != FALSE);
        runOwnedOnHost(f.host, [&] {
            CHECK(SetWindowPos(f.host.hwnd(), nullptr, info.rcMonitor.left + 40, info.rcMonitor.top + 40, 0, 0,
                               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        });
        f.transition(true, true, false);
        CHECK(f.instance->counters().surfaceGenerations >= initial.surfaceGenerations + 8);
        CHECK(f.instance->window() == overlayWindow);
        CHECK(MonitorFromWindow(f.host.hwnd(), MONITOR_DEFAULTTONEAREST) == monitors[1]);
    } else {
        std::puts("NOT_RUN monitor-change: only one display is attached");
    }

    // With static closed content, the renderer must settle without requesting new frames.
    f.content.setGuiState(0);
    f.instance->invalidate();
    waitPresentedState(0);
    const auto idleStart = f.instance->counters();
    const uint64_t observationStart = core::Clock::nanoseconds();
    REQUIRE(waitUntil([&] { return core::Clock::nanoseconds() >= observationStart + 500'000'000; }, 1000));
    const auto idleEnd = f.instance->counters();
    CHECK(idleEnd.frameRequests == idleStart.frameRequests);
    CHECK(idleEnd.renders <= idleStart.renders + 1);
    CHECK(idleEnd.wakeups <= idleStart.wakeups + 8);
    CHECK(idleEnd.overlayGpuBytes <= idleStart.overlayGpuBytes + 1024 * 1024);

    std::printf("OD-09 diagnostics adapter=%s burst_states=200 acknowledged_pairs=5 devices=%llu losses=%llu surfaces=%llu "
                "surface_generations=%llu presents=%llu requests=%llu coalesced=%llu "
                "idle_500ms_requests=%llu idle_wakeups=%llu idle_renders=%llu burst_and_pairs_private_growth=%llu\n",
                args().adapterName.c_str(), static_cast<unsigned long long>(afterCycles.deviceCreates),
                static_cast<unsigned long long>(afterCycles.deviceLosses),
                static_cast<unsigned long long>(afterCycles.surfaceCreates),
                static_cast<unsigned long long>(afterCycles.surfaceGenerations),
                static_cast<unsigned long long>(afterCycles.presents),
                static_cast<unsigned long long>(afterCycles.frameRequests),
                static_cast<unsigned long long>(afterCycles.coalescedRequests),
                static_cast<unsigned long long>(idleEnd.frameRequests - idleStart.frameRequests),
                static_cast<unsigned long long>(idleEnd.wakeups - idleStart.wakeups),
                static_cast<unsigned long long>(idleEnd.renders - idleStart.renders),
                static_cast<unsigned long long>(burstPrivateGrowth));

    f.stop();
}
}  // namespace

int main(int argc, char** argv) {
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
