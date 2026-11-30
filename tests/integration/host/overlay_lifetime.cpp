// OD-09 regression: rendering content remains attached to one overlay instance while its
// configuration-interface state changes. Test-only; no product instrumentation is added.
#include "../gfx/gfx_harness.h"
#include <psapi.h>
#include <d3d11.h>
#include <wrl/client.h>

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
bool mutateIgnoreFullViewport = false;
bool mutateBlankReadback = false;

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
            list_.rect(RectF{40, 40, 240, 100}, Color::rgb(0xD02040, 0xE0), 8);
            if (!mutateIgnoreFullViewport) sink.requestFullViewport();
            sink.add(list_, RectF{40, 40, 240, 100});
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

// This test uses its own synchronized host window because the shared S02 HostWindow constructor
// signals readiness after releasing the lock, allowing its stack condition variable to be destroyed
// before notify_one(). The OD-09 test does not exercise that unsafe startup path.
class OwnedHostWindow {
public:
    OwnedHostWindow(int clientW = 800, int clientH = 500) {
        auto startup = std::make_shared<Startup>();
        thread_ = std::thread([startup, clientW, clientH] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof wc;
            wc.lpfnWndProc = &OwnedHostWindow::proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH));
            wc.lpszClassName = L"MotchiOD09OwnedTestHost";
            RegisterClassExW(&wc);
            RECT r{0, 0, clientW, clientH};
            AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
            HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Motchi OD-09 owned test host",
                                        WS_OVERLAPPEDWINDOW, 60, 60, r.right - r.left, r.bottom - r.top,
                                        nullptr, nullptr, wc.hInstance, nullptr);
            if (hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            {
                std::lock_guard lock(startup->mutex);
                startup->hwnd = hwnd;
                startup->threadId = GetCurrentThreadId();
                startup->ready = true;
                startup->cv.notify_one();
            }
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == kRun) {
                    auto* fn = reinterpret_cast<std::function<void()>*>(msg.lParam);
                    (*fn)();
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
        });
        std::unique_lock lock(startup->mutex);
        if (!startup->cv.wait_for(lock, std::chrono::seconds(10), [&] { return startup->ready; }))
            failStopProcess("owned host window startup timed out");
        hwnd_ = startup->hwnd;
        threadId_ = startup->threadId;
        if (!hwnd_) failStopProcess("owned host window creation failed");
    }

    ~OwnedHostWindow() {
        if (!PostThreadMessageW(threadId_, WM_QUIT, 0, 0))
            failStopProcess("owned host quit submission failed");
        if (WaitForSingleObject(thread_.native_handle(), 10000) != WAIT_OBJECT_0)
            failStopProcess("owned host exit timed out");
        thread_.join();
    }

    HWND hwnd() const noexcept { return hwnd_; }
    DWORD threadId() const noexcept { return threadId_; }

    motchi_rt_surface_info surface(uint64_t generation, bool focused, uint32_t dpiOverride = 0) const {
        motchi_rt_surface_info s{};
        s.struct_size = MOTCHI_RT_SURFACE_INFO_SIZE_V1_0;
        s.surface_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd_));
        s.generation = generation;
        const bool minimized = IsIconic(hwnd_) != FALSE;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        s.flags = (IsWindowVisible(hwnd_) ? MOTCHI_RT_SURFACE_VISIBLE : 0u) |
                  (minimized ? MOTCHI_RT_SURFACE_MINIMIZED : 0u) |
                  (focused ? MOTCHI_RT_SURFACE_FOCUSED : 0u);
        if (!minimized) {
            s.client_width = static_cast<uint32_t>(rc.right - rc.left);
            s.client_height = static_cast<uint32_t>(rc.bottom - rc.top);
            if (s.client_width == 0 || s.client_height == 0) {
                s.client_width = s.client_height = 0;
                s.flags |= MOTCHI_RT_SURFACE_MINIMIZED;
            } else {
                s.framebuffer_width = s.client_width;
                s.framebuffer_height = s.client_height;
            }
        }
        const UINT dpi = GetDpiForWindow(hwnd_);
        s.dpi_x = s.dpi_y = dpiOverride ? dpiOverride : (dpi ? dpi : 96);
        return s;
    }

    RECT clientScreenRect() const {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        POINT topLeft{0, 0};
        ClientToScreen(hwnd_, &topLeft);
        return RECT{topLeft.x, topLeft.y, topLeft.x + rc.right, topLeft.y + rc.bottom};
    }

private:
    struct Startup { std::mutex mutex; std::condition_variable cv; bool ready = false; HWND hwnd = nullptr; DWORD threadId = 0; };
    static constexpr UINT kRun = WM_APP + 17;
    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_CLOSE) return 0;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    std::thread thread_;
    HWND hwnd_ = nullptr;
    DWORD threadId_ = 0;
};

void runOwnedOnHost(OwnedHostWindow& host, std::function<void()> fn) {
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
            if (expectedWindow) checkPresentedOverlay(lastBuildState());
        } else {
            REQUIRE(waitUntil([&] {
                return instance->window() && IsWindowVisible(instance->window()) == FALSE &&
                       (!overlayWasVisible || instance->counters().hides > before.hides);
            }, 3000));
        }
        return snapshot;
    }

    uint32_t lastBuildState() const { return content.lastBuild().state; }

    void checkPresentedOverlay(uint32_t state) {
        const HWND hwnd = instance->window();
        CHECK(hwnd == expectedWindow && hwnd && IsWindow(hwnd));
        if (!hwnd) return;
        CHECK(IsWindowVisible(hwnd) != FALSE);
        RECT expected = host.clientScreenRect();
        if (state != 1) {
            expected.right = std::min<LONG>(expected.right, expected.left + 256);
            expected.bottom = std::min<LONG>(expected.bottom, expected.top + 128);
        }
        RECT actual{};
        CHECK(GetWindowRect(hwnd, &actual) != FALSE);
        CHECK(EqualRect(&actual, &expected) != FALSE);
    }

    std::optional<COLORREF> captureDesktopPixel(HWND window, int x, int y, HRESULT& captureStatus) {
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory1> factory;
        captureStatus = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(captureStatus)) return {};
        const HMONITOR wantedMonitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        ComPtr<IDXGIOutput1> output;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<IDXGIOutputDuplication> duplication;
        for (UINT adapterIndex = 0; !output; ++adapterIndex) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(adapterIndex, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT outputIndex = 0;; ++outputIndex) {
                ComPtr<IDXGIOutput> candidate;
                if (adapter->EnumOutputs(outputIndex, &candidate) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC outputDesc{};
                if (SUCCEEDED(candidate->GetDesc(&outputDesc)) && outputDesc.Monitor == wantedMonitor) {
                    captureStatus = candidate.As(&output);
                    if (FAILED(captureStatus)) return {};
                    captureStatus = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                                      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                                      D3D11_SDK_VERSION, &device, nullptr, &context);
                    if (FAILED(captureStatus)) return {};
                    const HRESULT duplicateHr = output->DuplicateOutput(device.Get(), &duplication);
                    if (FAILED(duplicateHr)) {
                        captureStatus = duplicateHr;
                        std::printf("OD-09 duplication unavailable hr=0x%08lX\n", static_cast<unsigned long>(duplicateHr));
                        return {};
                    }
                    break;
                }
            }
        }
        if (!duplication) return {};
        DXGI_OUTPUT_DESC outputDesc{};
        captureStatus = output->GetDesc(&outputDesc);
        if (FAILED(captureStatus)) return {};
        const int localX = x - outputDesc.DesktopCoordinates.left;
        const int localY = y - outputDesc.DesktopCoordinates.top;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            DXGI_OUTDUPL_FRAME_INFO frameInfo{};
            ComPtr<IDXGIResource> resource;
            const HRESULT acquired = duplication->AcquireNextFrame(100, &frameInfo, &resource);
            if (acquired == DXGI_ERROR_WAIT_TIMEOUT) continue;
            captureStatus = acquired;
            if (FAILED(acquired)) return {};
            ComPtr<ID3D11Texture2D> source;
            if (FAILED(resource.As(&source))) { duplication->ReleaseFrame(); return {}; }
            D3D11_TEXTURE2D_DESC desc{};
            source->GetDesc(&desc);
            if (localX < 0 || localY < 0 || static_cast<UINT>(localX) >= desc.Width ||
                static_cast<UINT>(localY) >= desc.Height) { duplication->ReleaseFrame(); return {}; }
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.MiscFlags = 0;
            ComPtr<ID3D11Texture2D> staging;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) { duplication->ReleaseFrame(); return {}; }
            context->CopyResource(staging.Get(), source.Get());
            duplication->ReleaseFrame();
            D3D11_MAPPED_SUBRESOURCE mapped{};
            captureStatus = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(captureStatus)) return {};
            const auto* pixel = static_cast<const uint8_t*>(mapped.pData) + size_t(localY) * mapped.RowPitch + size_t(localX) * 4;
            const COLORREF result = RGB(pixel[2], pixel[1], pixel[0]);
            std::printf("OD-09 compositor patch screen=(%d,%d) desktop_origin=(%ld,%ld) "
                        "local=(%d,%d) format=%u BGRA8_rows=5x5\n",
                        x, y, outputDesc.DesktopCoordinates.left, outputDesc.DesktopCoordinates.top,
                        localX, localY, static_cast<unsigned>(desc.Format));
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int px = localX + dx, py = localY + dy;
                    if (px < 0 || py < 0 || static_cast<UINT>(px) >= desc.Width ||
                        static_cast<UINT>(py) >= desc.Height) {
                        std::printf(" -- -- --");
                        continue;
                    }
                    const auto* sample = static_cast<const uint8_t*>(mapped.pData) +
                        size_t(py) * mapped.RowPitch + size_t(px) * 4;
                    std::printf(" %02X%02X%02X", sample[2], sample[1], sample[0]);
                }
                std::putchar('\n');
            }
            context->Unmap(staging.Get(), 0);
            captureStatus = S_OK;
            return result;
        }
        return {};
    }

    void checkPresentedContent(uint32_t state) {
        bool raised = false;
        runOwnedOnHost(host, [&] {
            raised = SetWindowPos(host.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                                  SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != FALSE;
        });
        CHECK(raised);
        const int x = state == 1 ? 50 : 20;
        const int y = state == 1 ? 50 : 20;
        const RECT client = host.clientScreenRect();
        HRESULT captureStatus = E_FAIL;
        auto pixel = mutateBlankReadback ? std::optional<COLORREF>{RGB(80, 80, 80)}
                                         : captureDesktopPixel(expectedWindow, client.left + x,
                                                               client.top + y, captureStatus);
        if (!pixel && captureStatus == E_ACCESSDENIED) {
            compositorCaptureBlocked = true;
            std::printf("OD-09 compositor marker state=%u BLOCKED: DXGI Desktop Duplication E_ACCESSDENIED\n", state);
            return;
        }
        REQUIRE(pixel.has_value());
        const int r = GetRValue(*pixel), g = GetGValue(*pixel), b = GetBValue(*pixel);
        RECT overlayRect{};
        const BOOL gotOverlayRect = GetWindowRect(expectedWindow, &overlayRect);
        RECT expectedRect = client;
        if (state != 1) {
            expectedRect.right = std::min<LONG>(expectedRect.right, expectedRect.left + 256);
            expectedRect.bottom = std::min<LONG>(expectedRect.bottom, expectedRect.top + 128);
        }
        std::printf("OD-09 compositor diagnostic state=%u hwnd=%p visible=%d rect_ok=%d "
                    "overlay_rect=(%ld,%ld)-(%ld,%ld) expected_rect=(%ld,%ld)-(%ld,%ld) "
                    "host_client=(%ld,%ld)-(%ld,%ld) "
                    "sample_screen=(%d,%d) pixel_rgb=(%d,%d,%d)\n",
                    state, static_cast<void*>(expectedWindow), IsWindowVisible(expectedWindow) != FALSE,
                    gotOverlayRect != FALSE, overlayRect.left, overlayRect.top, overlayRect.right,
                    overlayRect.bottom, expectedRect.left, expectedRect.top, expectedRect.right,
                    expectedRect.bottom, client.left, client.top, client.right, client.bottom,
                    client.left + x, client.top + y, r, g, b);
        std::fflush(stdout);
        // Closed marker is opaque blue. The open GUI's opaque red panel is alpha blended; accept a
        // broad red-dominant range while rejecting blank or wrong-state compositor output.
        const bool markerVisible = state == 1 ? (r > 110 && r > g * 3 / 2 && r > b * 3 / 2)
                                              : (b > 90 && b > r * 3 / 2 && b > g * 3 / 2);
        CHECK(markerVisible);
        if (markerVisible)
            std::printf("OD-09 compositor marker state=%u pixel_rgb=%d,%d,%d PASS\n", state, r, g, b);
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
        const HWND stoppedWindow = expectedWindow;
        CHECK(stoppedWindow && !IsWindow(stoppedWindow));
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

    OwnedHostWindow host;
    DiagnosticContent content;
    TestGpuObserver gpu;
    Readiness ready;
    overlay::OverlayOptions options;
    std::unique_ptr<overlay::Overlay> instance;
    HWND expectedWindow = nullptr;
    bool compositorCaptureBlocked = false;
    motchi_rt_surface_info lastPublished{};
    uint64_t surface = 0;
};

TEST_CASE("overlay-lifetime") {
    Fixture f;
    REQUIRE(f.publish(true, true, false) == MOTCHI_RT_OK);
    REQUIRE(waitUntil([&] { return f.instance->counters().presents >= 1; }, 5000));
    const HWND overlayWindow = f.instance->window();
    REQUIRE(overlayWindow && IsWindow(overlayWindow));
    f.expectedWindow = overlayWindow;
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
        if (state <= 1) f.checkPresentedOverlay(state);
    };
    waitPresentedState(0);
    waitPresentedState(1);
    if (!mutateIgnoreFullViewport) {
        f.checkPresentedContent(0);
        f.checkPresentedContent(1);
    }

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
    f.content.setGuiState(0);
    auto generation = f.surface;
    f.transition(true, false, false, 96, true); // focus is a synthetic host fact
    f.transition(false, false, false, 96, true); // visibility is synthetic
    f.transition(false, false, true, 96, true); // minimize is synthetic; host HWND stays intact
    f.transition(true, true, false);
    f.checkPresentedOverlay(0);
    runOwnedOnHost(f.host, [&] {
        RECT r{0, 0, 1024, 640};
        CHECK(AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0) != FALSE);
        CHECK(SetWindowPos(f.host.hwnd(), nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    });
    f.transition(true, true, false);
    f.checkPresentedOverlay(0);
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
    f.checkPresentedOverlay(0);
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
        f.checkPresentedOverlay(0);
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
    if (f.compositorCaptureBlocked) skipBlocked("DXGI Desktop Duplication access denied by execution environment");
}
}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--mutation-ignore-full-viewport") == 0) mutateIgnoreFullViewport = true;
        else if (std::strcmp(argv[i], "--mutation-blank-readback") == 0) mutateBlankReadback = true;
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
