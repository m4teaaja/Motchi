// OD-09 regression: rendering content remains attached to one overlay instance while its
// configuration-interface state changes. Test-only; no product instrumentation is added.
#include "../gfx/direct_render.h"
#include "motchi/core/scope_exit.h"
#include <psapi.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

using namespace motchi;
using namespace motchi::gfxtest;

namespace {
bool mutateIgnoreFullViewport = false;
bool mutateBlankReadback = false;
bool diagnoseLateOwnerPromotion = false;
bool standaloneOwnerMode = false;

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
            // Establish desktop stacking before the overlay binds a composition target and presents.
            const DWORD exStyle = diagnoseLateOwnerPromotion || standaloneOwnerMode ? 0 : WS_EX_TOPMOST;
            HWND hwnd = CreateWindowExW(exStyle, wc.lpszClassName, L"Motchi OD-09 owned test host",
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

    static bool markerColorMatches(uint32_t state, COLORREF pixel) {
        const int r = GetRValue(pixel), g = GetGValue(pixel), b = GetBValue(pixel);
        return state == 1 ? (r > 110 && r > g * 3 / 2 && r > b * 3 / 2)
                          : (b > 90 && b > r * 3 / 2 && b > g * 3 / 2);
    }

    std::optional<COLORREF> captureDesktopPixel(HWND window, uint32_t state, const char* phase, int x, int y,
                                                 const RECT& overlayRect, HRESULT& captureStatus) {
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
                    if (outputDesc.Rotation != DXGI_MODE_ROTATION_IDENTITY) {
                        compositorRotationBlocked = true;
                        captureStatus = DXGI_ERROR_UNSUPPORTED;
                        std::printf("OD-09 compositor capture state=%u phase=%s BLOCKED: rotated output rotation=%u; no texture sampling attempted\n",
                                    state, phase, static_cast<unsigned>(outputDesc.Rotation));
                        return {};
                    }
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
        if (outputDesc.Rotation != DXGI_MODE_ROTATION_IDENTITY) {
            compositorRotationBlocked = true;
            captureStatus = DXGI_ERROR_UNSUPPORTED;
            std::printf("OD-09 compositor capture state=%u phase=%s BLOCKED: rotated output rotation=%u; no texture sampling attempted\n",
                        state, phase, static_cast<unsigned>(outputDesc.Rotation));
            return {};
        }
        const int localX = x - outputDesc.DesktopCoordinates.left;
        const int localY = y - outputDesc.DesktopCoordinates.top;
        const int emptyX = host.clientScreenRect().left + 600;
        const int emptyY = host.clientScreenRect().top + 400;
        const int emptyLocalX = emptyX - outputDesc.DesktopCoordinates.left;
        const int emptyLocalY = emptyY - outputDesc.DesktopCoordinates.top;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        uint64_t acquiredFrames = 0;
        DXGI_OUTDUPL_FRAME_INFO lastFrameInfo{};
        COLORREF lastPixel = RGB(0, 0, 0);
        ComPtr<ID3D11Texture2D> staging;
        D3D11_TEXTURE2D_DESC stagingDesc{};
        auto reportFailureDiagnostics = [&](const D3D11_MAPPED_SUBRESOURCE& mapped) {
            const auto* bytes = static_cast<const uint8_t*>(mapped.pData);
            auto rgbAt = [&](int px, int py, uint32_t& rgb) {
                if (!bytes || px < 0 || py < 0 || static_cast<UINT>(px) >= stagingDesc.Width ||
                    static_cast<UINT>(py) >= stagingDesc.Height || size_t(px) * 4 + 4 > mapped.RowPitch)
                    return false;
                const auto* p = bytes + size_t(py) * mapped.RowPitch + size_t(px) * 4;
                rgb = (uint32_t(p[2]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[0]);
                return true;
            };
            const LONG left = std::max<LONG>(overlayRect.left, outputDesc.DesktopCoordinates.left);
            const LONG top = std::max<LONG>(overlayRect.top, outputDesc.DesktopCoordinates.top);
            const LONG right = std::min<LONG>(overlayRect.right, outputDesc.DesktopCoordinates.right);
            const LONG bottom = std::min<LONG>(overlayRect.bottom, outputDesc.DesktopCoordinates.bottom);
            size_t nonBlack = 0;
            LONG minX = LONG_MAX, minY = LONG_MAX, maxX = -1, maxY = -1;
            std::unordered_map<uint32_t, size_t> frequencies;
            if (left < right && top < bottom) {
                for (LONG sy = top; sy < bottom; ++sy) for (LONG sx = left; sx < right; ++sx) {
                    const int px = sx - outputDesc.DesktopCoordinates.left;
                    const int py = sy - outputDesc.DesktopCoordinates.top;
                    uint32_t rgb = 0;
                    if (!rgbAt(px, py, rgb)) continue;
                    if (rgb != 0) {
                        ++nonBlack;
                        minX = std::min(minX, sx - overlayRect.left);
                        minY = std::min(minY, sy - overlayRect.top);
                        maxX = std::max(maxX, sx - overlayRect.left);
                        maxY = std::max(maxY, sy - overlayRect.top);
                    }
                    ++frequencies[rgb];
                }
            }
            std::vector<std::pair<uint32_t, size_t>> colors(frequencies.begin(), frequencies.end());
            std::sort(colors.begin(), colors.end(), [](const auto& a, const auto& b) {
                return a.second > b.second || (a.second == b.second && a.first < b.first);
            });
            std::printf("OD-09 failure diagnostics state=%u overlay_pixels=%ldx%ld "
                        "non_black=%zu bbox_valid=%d bbox_non_black_local=(%ld,%ld)-(%ld,%ld) top_colors=",
                        state, right - left, bottom - top,
                        nonBlack, maxX >= 0, minX, minY, maxX, maxY);
            for (size_t i = 0; i < std::min<size_t>(5, colors.size()); ++i)
                std::printf(" #%06X:%zu", colors[i].first, colors[i].second);
            std::putchar('\n');
            constexpr int patch = 64;
            const int patchLeft = std::clamp(emptyLocalX, 0, static_cast<int>(stagingDesc.Width));
            const int patchTop = std::clamp(emptyLocalY, 0, static_cast<int>(stagingDesc.Height));
            const int patchRight = std::clamp(emptyLocalX + patch, 0, static_cast<int>(stagingDesc.Width));
            const int patchBottom = std::clamp(emptyLocalY + patch, 0, static_cast<int>(stagingDesc.Height));
            size_t patchNonBlack = 0;
            for (int py = patchTop; py < patchBottom; ++py) for (int px = patchLeft; px < patchRight; ++px) {
                uint32_t rgb = 0;
                if (rgbAt(px, py, rgb) && rgb != 0) ++patchNonBlack;
            }
            std::printf("OD-09 live-desktop patch state=%u screen=(%d,%d)-(%d,%d) "
                        "outside_diagnostic_content=(600,400) clipped_patch_non_black=%zu/%d\n",
                        state, outputDesc.DesktopCoordinates.left + patchLeft,
                        outputDesc.DesktopCoordinates.top + patchTop,
                        outputDesc.DesktopCoordinates.left + patchRight,
                        outputDesc.DesktopCoordinates.top + patchBottom, patchNonBlack,
                        (patchRight - patchLeft) * (patchBottom - patchTop));
            std::fflush(stdout);
        };
        while (std::chrono::steady_clock::now() < deadline) {
            DXGI_OUTDUPL_FRAME_INFO frameInfo{};
            ComPtr<IDXGIResource> resource;
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            const UINT waitMs = static_cast<UINT>(std::clamp<int64_t>(remaining.count(), 1, 100));
            const HRESULT acquired = duplication->AcquireNextFrame(waitMs, &frameInfo, &resource);
            if (acquired == DXGI_ERROR_WAIT_TIMEOUT) continue;
            captureStatus = acquired;
            if (FAILED(acquired)) return {};
            ++acquiredFrames;
            lastFrameInfo = frameInfo;
            ComPtr<ID3D11Texture2D> source;
            if (FAILED(resource.As(&source))) { duplication->ReleaseFrame(); return {}; }
            D3D11_TEXTURE2D_DESC desc{};
            source->GetDesc(&desc);
            if (localX < 0 || localY < 0 || static_cast<UINT>(localX) >= desc.Width ||
                static_cast<UINT>(localY) >= desc.Height) { duplication->ReleaseFrame(); return {}; }
            if (!staging) {
                stagingDesc = desc;
                stagingDesc.Usage = D3D11_USAGE_STAGING;
                stagingDesc.BindFlags = 0;
                stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                stagingDesc.MiscFlags = 0;
                if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, &staging))) {
                    duplication->ReleaseFrame(); return {};
                }
            }
            context->CopyResource(staging.Get(), source.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT mapStatus = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(mapStatus)) { duplication->ReleaseFrame(); captureStatus = mapStatus; return {}; }
            if (!mapped.pData || size_t(localX) * 4 + 4 > mapped.RowPitch) {
                context->Unmap(staging.Get(), 0);
                duplication->ReleaseFrame();
                captureStatus = DXGI_ERROR_INVALID_CALL;
                return {};
            }
            const auto* pixel = static_cast<const uint8_t*>(mapped.pData) + size_t(localY) * mapped.RowPitch + size_t(localX) * 4;
            const COLORREF result = RGB(pixel[2], pixel[1], pixel[0]);
            lastPixel = result;
            const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            std::printf("OD-09 capture poll state=%u presents=%llu timestamp=%lld accumulated=%u "
                        "frame=%llu elapsed_clock_us=%lld pixel_rgb=(%u,%u,%u)\n",
                        state, static_cast<unsigned long long>(instance->counters().presents),
                        static_cast<long long>(frameInfo.LastPresentTime.QuadPart), frameInfo.AccumulatedFrames,
                        static_cast<unsigned long long>(acquiredFrames), static_cast<long long>(elapsedUs),
                        GetRValue(result), GetGValue(result), GetBValue(result));
            const bool visible = markerColorMatches(state, result);
            if (visible && !mutateBlankReadback) {
                context->Unmap(staging.Get(), 0);
                duplication->ReleaseFrame();
                std::printf("OD-09 capture poll result state=%u marker=visible frames=%llu presents=%llu "
                            "last_present_qpc=%lld accumulated=%u\n", state,
                            static_cast<unsigned long long>(acquiredFrames),
                            static_cast<unsigned long long>(instance->counters().presents),
                            static_cast<long long>(lastFrameInfo.LastPresentTime.QuadPart), lastFrameInfo.AccumulatedFrames);
                return result;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                reportFailureDiagnostics(mapped);
                context->Unmap(staging.Get(), 0);
                duplication->ReleaseFrame();
                std::printf("OD-09 capture poll result state=%u marker=invisible frames=%llu presents=%llu "
                            "last_present_qpc=%lld accumulated=%u format=%u\n", state,
                            static_cast<unsigned long long>(acquiredFrames),
                            static_cast<unsigned long long>(instance->counters().presents),
                            static_cast<long long>(lastFrameInfo.LastPresentTime.QuadPart), lastFrameInfo.AccumulatedFrames,
                            static_cast<unsigned>(desc.Format));
                captureStatus = S_OK;
                return result;
            }
            context->Unmap(staging.Get(), 0);
            duplication->ReleaseFrame();
            continue;
        }
        if (staging && acquiredFrames) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            captureStatus = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
            if (SUCCEEDED(captureStatus)) {
                reportFailureDiagnostics(mapped);
                context->Unmap(staging.Get(), 0);
                captureStatus = S_OK;
                std::printf("OD-09 capture poll result state=%u marker=invisible timeout_ms=2000 frames=%llu "
                            "presents=%llu last_present_qpc=%lld accumulated=%u format=%u pixel_rgb=(%u,%u,%u)\n",
                            state, static_cast<unsigned long long>(acquiredFrames),
                            static_cast<unsigned long long>(instance->counters().presents),
                            static_cast<long long>(lastFrameInfo.LastPresentTime.QuadPart),
                            lastFrameInfo.AccumulatedFrames, static_cast<unsigned>(stagingDesc.Format),
                            GetRValue(lastPixel), GetGValue(lastPixel), GetBValue(lastPixel));
                return lastPixel;
            }
        }
        return {};
    }

    void checkPresentedContent(uint32_t state, bool afterClose) {
        if (diagnoseLateOwnerPromotion) {
            bool raised = false;
            runOwnedOnHost(host, [&] {
                raised = SetWindowPos(host.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                                      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != FALSE;
            });
            CHECK(raised);
        }
        const bool ownerTopmost = (GetWindowLongPtrW(host.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        CHECK(standaloneOwnerMode ? !ownerTopmost : ownerTopmost);
        if (standaloneOwnerMode) {
            CHECK(GetForegroundWindow() == host.hwnd());
            CHECK(GetWindow(expectedWindow, GW_OWNER) == host.hwnd());
            HWND windows[] = {host.hwnd(), expectedWindow, nullptr};
            EnumWindows(firstInZOrder, reinterpret_cast<LPARAM>(windows));
            CHECK(windows[2] == expectedWindow);
            std::printf("OD-09 standalone foreground state=%u phase=%s foreground_owner=%d gw_owner_match=%d overlay_above_owner=%d owner_topmost=%d\n",
                        state, afterClose ? "after-close" : state == 1 ? "open" : "startup-closed",
                        GetForegroundWindow() == host.hwnd(), GetWindow(expectedWindow, GW_OWNER) == host.hwnd(),
                        windows[2] == expectedWindow, ownerTopmost);
        }
        const int x = state == 1 ? 50 : 20;
        const int y = state == 1 ? 50 : 20;
        const RECT client = host.clientScreenRect();
        const auto mark = content.lastBuild();
        const auto draw = instance->counters();
        const char* phase = afterClose ? "after-close" : state == 1 ? "open" : "startup-closed";
        CHECK(draw.lastDrawCalls == 1 && draw.lastInstances == 1);
        std::printf("OD-09 submission state=%u phase=%s owner_promotion=%s generation=%llu build=%llu "
                    "presents=%llu capacity=%ux%u buffer_resizes=%llu draw_calls=%u instances=%u\n",
                    state, phase, diagnoseLateOwnerPromotion ? "late" : "early",
                    static_cast<unsigned long long>(mark.generation),
                    static_cast<unsigned long long>(mark.serial),
                    static_cast<unsigned long long>(draw.presents),
                    draw.surfaceCapacityWidth, draw.surfaceCapacityHeight,
                    static_cast<unsigned long long>(draw.surfaceResizes), draw.lastDrawCalls, draw.lastInstances);
        HRESULT captureStatus = E_FAIL;
        RECT overlayRect{};
        const BOOL gotOverlayRect = GetWindowRect(expectedWindow, &overlayRect);
        RECT expectedRect = client;
        if (state != 1) {
            expectedRect.right = std::min<LONG>(expectedRect.right, expectedRect.left + 256);
            expectedRect.bottom = std::min<LONG>(expectedRect.bottom, expectedRect.top + 128);
        }
        const LONG_PTR exStyle = GetWindowLongPtrW(expectedWindow, GWL_EXSTYLE);
        DWORD affinity = 0;
        SetLastError(ERROR_SUCCESS);
        const BOOL affinityQuery = GetWindowDisplayAffinity(expectedWindow, &affinity);
        const DWORD affinityError = affinityQuery ? ERROR_SUCCESS : GetLastError();
        const bool rectMatches = gotOverlayRect && EqualRect(&overlayRect, &expectedRect);
        std::printf("OD-09 window facts state=%u visible=%d rect_query_ok=%d rect_matches_expected=%d "
                    "overlay_rect=(%ld,%ld)-(%ld,%ld) expected_rect=(%ld,%ld)-(%ld,%ld) "
                    "exstyle=0x%llX layered=%d noredirectionbitmap=%d transparent=%d "
                    "display_affinity_query_ok=%d affinity=0x%08lX affinity_error=%lu "
                    "dcomp_alpha_mode=PREMULTIPLIED(runtime-query-unavailable; composition_surface.cpp:41) "
                    "marker_rgb_expected=%s alpha=%s draw_rect=(%.0f,%.0f,%.0f,%.0f) sample_client=(%d,%d)\n",
                    state, IsWindowVisible(expectedWindow) != FALSE, gotOverlayRect != FALSE, rectMatches,
                    overlayRect.left, overlayRect.top, overlayRect.right, overlayRect.bottom,
                    expectedRect.left, expectedRect.top, expectedRect.right, expectedRect.bottom,
                    static_cast<unsigned long long>(exStyle), (exStyle & WS_EX_LAYERED) != 0,
                    (exStyle & WS_EX_NOREDIRECTIONBITMAP) != 0, (exStyle & WS_EX_TRANSPARENT) != 0,
                    affinityQuery != FALSE, static_cast<unsigned long>(affinity), static_cast<unsigned long>(affinityError),
                    state == 1 ? "#D02040" : "#204080", state == 1 ? "0xE0" : "0xFF",
                    state == 1 ? 40.0 : 12.0, state == 1 ? 40.0 : 12.0,
                    state == 1 ? 240.0 : 180.0, state == 1 ? 100.0 : 40.0, x, y);
        std::fflush(stdout);
        auto pixel = gotOverlayRect ? captureDesktopPixel(expectedWindow, state, phase, client.left + x,
                                                           client.top + y, overlayRect, captureStatus)
                                    : std::optional<COLORREF>{};
        if (!pixel || !markerColorMatches(state, *pixel)) {
            // Independent desktop read using the same raster operation as standalone pixel parity.
            const auto gdi = captureComposedPixel(client.left + x, client.top + y);
            HWND windows[] = {host.hwnd(), expectedWindow, nullptr};
            EnumWindows(firstInZOrder, reinterpret_cast<LPARAM>(windows));
            std::printf("OD-09 independent read state=%u phase=%s gdi_rgb=%s%02X%02X%02X overlay_above_owner=%d\n",
                        state, phase,
                        gdi == CLR_INVALID ? "unavailable:" : "",
                        GetRValue(gdi), GetGValue(gdi), GetBValue(gdi),
                        windows[2] == expectedWindow);
        }
        if (mutateBlankReadback) pixel = RGB(80, 80, 80);
        if (compositorRotationBlocked) return;
        if (!pixel && captureStatus == E_ACCESSDENIED) {
            compositorCaptureBlocked = true;
            std::printf("OD-09 compositor marker state=%u BLOCKED: DXGI Desktop Duplication E_ACCESSDENIED\n", state);
            return;
        }
        REQUIRE(pixel.has_value());
        const int r = GetRValue(*pixel), g = GetGValue(*pixel), b = GetBValue(*pixel);
        std::printf("OD-09 compositor diagnostic state=%u hwnd=%p visible=%d rect_query_ok=%d rect_matches_expected=%d "
                    "overlay_rect=(%ld,%ld)-(%ld,%ld) expected_rect=(%ld,%ld)-(%ld,%ld) "
                    "host_client=(%ld,%ld)-(%ld,%ld) sample_screen=(%d,%d) "
                    "marker_rgb_expected=state%u:%s marker_draw_rect=(%.0f,%.0f,%.0f,%.0f) "
                    "exstyle=0x%llX layered=%d noredirectionbitmap=%d transparent=%d "
                    "display_affinity_query_ok=%d affinity=0x%08lX affinity_error=%lu "
                    "dcomp_alpha_mode=PREMULTIPLIED(runtime-query-unavailable; see composition_surface.cpp:41) "
                    "pixel_rgb=(%d,%d,%d)\n",
                    state, static_cast<void*>(expectedWindow), IsWindowVisible(expectedWindow) != FALSE,
                    gotOverlayRect != FALSE, rectMatches, overlayRect.left, overlayRect.top, overlayRect.right,
                    overlayRect.bottom, expectedRect.left, expectedRect.top, expectedRect.right,
                    expectedRect.bottom, client.left, client.top, client.right, client.bottom,
                    client.left + x, client.top + y, state, state == 1 ? "D02040/alpha=E0" : "204080/alpha=FF",
                    state == 1 ? 40.0 : 12.0, state == 1 ? 40.0 : 12.0,
                    state == 1 ? 240.0 : 180.0, state == 1 ? 100.0 : 40.0,
                    static_cast<unsigned long long>(exStyle), (exStyle & WS_EX_LAYERED) != 0,
                    (exStyle & WS_EX_NOREDIRECTIONBITMAP) != 0, (exStyle & WS_EX_TRANSPARENT) != 0,
                    affinityQuery != FALSE, static_cast<unsigned long>(affinity), static_cast<unsigned long>(affinityError),
                    r, g, b);
        std::fflush(stdout);
        // Diagnostic marker colors identify the two synthetic content states. The open marker is
        // alpha blended; accept a broad red-dominant range while rejecting blank/wrong-state output.
        const bool markerVisible = markerColorMatches(state, *pixel);
        CHECK(markerVisible);
        if (markerVisible)
            std::printf("OD-09 compositor marker state=%u pixel_rgb=%d,%d,%d PASS\n", state, r, g, b);
    }

    static BOOL CALLBACK firstInZOrder(HWND hwnd, LPARAM data) {
        auto* windows = reinterpret_cast<HWND*>(data);
        if (hwnd != windows[0] && hwnd != windows[1]) return TRUE;
        windows[2] = hwnd;
        return FALSE;
    }

    static COLORREF captureComposedPixel(int x, int y) {
        HDC screen = GetDC(nullptr);
        if (!screen) return CLR_INVALID;
        ScopeExit release([screen] { ReleaseDC(nullptr, screen); });
        HDC memory = CreateCompatibleDC(screen);
        if (!memory) return CLR_INVALID;
        ScopeExit deleteDc([memory] { DeleteDC(memory); });
        HBITMAP bitmap = CreateCompatibleBitmap(screen, 1, 1);
        if (!bitmap) return CLR_INVALID;
        ScopeExit deleteBitmap([bitmap] { DeleteObject(bitmap); });
        const HGDIOBJ old = SelectObject(memory, bitmap);
        if (!old) return CLR_INVALID;
        ScopeExit deselect([memory, old] { SelectObject(memory, old); });
        if (!BitBlt(memory, 0, 0, 1, 1, screen, x, y, SRCCOPY | CAPTUREBLT)) return CLR_INVALID;
        return GetPixel(memory, 0, 0);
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
    bool compositorRotationBlocked = false;
    motchi_rt_surface_info lastPublished{};
    uint64_t surface = 0;
};

TEST_CASE("marker-back-buffer") {
    CompositionWindow window(256, 128);
    REQUIRE(window.hwnd());
    gfx::GpuDevice probe;
    if (!probe.create(false, window.hwnd(), args().adapter)) skipBlocked("requested GPU adapter unavailable");
    probe.destroy();

    DirectStack stack;
    ScopeExit release([&] {
        if (!stack.release()) failStopProcess("marker back-buffer GPU did not retire");
    });
    REQUIRE(stack.create(window.hwnd(), 256, 128));
    DiagnosticContent content;
    overlay::SurfaceSnapshot surface;
    overlay::FrameContext frame{&surface, {800, 500}};
    overlay::ContentSink sink;
    auto render = [&](uint32_t state) {
        content.setGuiState(state);
        sink.clear();
        content.build(frame, sink);
        REQUIRE(sink.size() == 1);
        const auto& entry = sink.at(0);
        UINT index = 0;
        REQUIRE(stack.frame({{entry.list, entry.opacity}}, &index) == gfx::Renderer::Status::Ok);
        return index;
    };
    auto checkClosedBuffer = [&] {
        const UINT index = render(0);
        UINT width = 0, height = 0;
        std::vector<uint8_t> pixels;
        REQUIRE(stack.readback(index, pixels, width, height));
        REQUIRE(width == 256 && height == 128);
        const auto* bgra = pixels.data() + (20 * width + 20) * 4;
        std::printf("OD-09 back buffer capacity=%ux%u content=%ux%u rgba=%02X%02X%02X%02X\n",
                    stack.surface.capacityWidth(), stack.surface.capacityHeight(), width, height,
                    bgra[2], bgra[1], bgra[0], bgra[3]);
        CHECK(bgra[2] == 0x20 && bgra[1] == 0x40 && bgra[0] == 0x80 && bgra[3] == 0xFF);
    };
    checkClosedBuffer();
    REQUIRE(stack.device.waitIdle(5000) == gfx::WaitResult::Completed);
    REQUIRE(stack.surface.resizeBuffers(800, 500));
    render(1);
    REQUIRE(stack.surface.setContentSize(256, 128));
    checkClosedBuffer();
}

TEST_CASE("overlay-lifetime") {
    Fixture f;
    REQUIRE(f.publish(true, true, false) == MOTCHI_RT_OK);
    REQUIRE(waitUntil([&] { return f.instance->counters().presents >= 1; }, 5000));
    const HWND overlayWindow = f.instance->window();
    REQUIRE(overlayWindow && IsWindow(overlayWindow));
    f.expectedWindow = overlayWindow;
    if (standaloneOwnerMode) {
        runOwnedOnHost(f.host, [&] { SetForegroundWindow(f.host.hwnd()); });
        if (!waitUntil([&] { return GetForegroundWindow() == f.host.hwnd(); }, 500)) {
            std::puts("OD-09 standalone foreground BLOCKED: Windows did not grant foreground activation; no pixel result claimed");
            skipBlocked("standalone foreground activation unavailable");
        }
    }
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
    // Capture each acknowledged state before publishing the next one.
    bool sawOpen = false;
    for (uint32_t state : {0u, 1u, 0u}) {
        waitPresentedState(state);
        if (!mutateIgnoreFullViewport) f.checkPresentedContent(state, state == 0 && sawOpen);
        sawOpen |= state == 1;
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
    if (standaloneOwnerMode) f.checkPresentedContent(0, true);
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
    if (f.compositorRotationBlocked) skipBlocked("rotated DXGI output is unsupported by this capture fixture");
    if (f.compositorCaptureBlocked) skipBlocked("DXGI Desktop Duplication access denied by execution environment");
}
}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--mutation-ignore-full-viewport") == 0) mutateIgnoreFullViewport = true;
        else if (std::strcmp(argv[i], "--mutation-blank-readback") == 0) mutateBlankReadback = true;
        else if (std::strcmp(argv[i], "--diagnose-late-owner-promotion") == 0) diagnoseLateOwnerPromotion = true;
        else if (std::strcmp(argv[i], "--owner-mode") == 0 && i + 1 < argc &&
                 std::strcmp(argv[i + 1], "standalone") == 0) standaloneOwnerMode = true;
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
