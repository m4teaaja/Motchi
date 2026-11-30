// Shared fixtures for the S02 GPU/desktop tests: a real host target window on its own thread (the role S04's
// standalone host plays), Runtime V1 surface publication from that window, a configurable content provider,
// a GPU lifecycle observer for real fault injection, adapter selection and evidence output. Test-only;
// independently authored.
#pragma once
#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../unit/gfx/gfx_test.h"
#include "crash_report.h"
#include "motchi/gfx/gpu_device.h"
#include "motchi/overlay/content.h"
#include "motchi/overlay/overlay.h"
#include "motchi/platform/clock.h"
#include "motchi/platform/com_ptr.h"

namespace motchi::gfxtest {

// ------------------------------------------------------------------------------------------ arguments

struct Args {
    gfx::AdapterPolicy adapter = gfx::AdapterPolicy::Hardware;
    std::string adapterName = "hardware";
    std::string outDir;     // evidence output directory (build tree)
    std::string expectDir;  // committed expected records (tests/visual/gfx/expected)
};
inline Args& args() {
    static Args a;
    return a;
}
inline void parseArgs(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--adapter") == 0) {
            args().adapterName = argv[i + 1];
            args().adapter = args().adapterName == "warp" ? gfx::AdapterPolicy::Warp : gfx::AdapterPolicy::Hardware;
        } else if (std::strcmp(argv[i], "--out") == 0) {
            args().outDir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--expect") == 0) {
            args().expectDir = argv[i + 1];
        }
    }
}

inline std::string outPath(const std::string& file) {
    if (args().outDir.empty()) return {};
    // Create every missing component (the evidence directory is two levels below the test output).
    for (size_t i = 3; i <= args().outDir.size(); ++i)
        if (i == args().outDir.size() || args().outDir[i] == '\\') CreateDirectoryA(args().outDir.substr(0, i).c_str(), nullptr);
    return args().outDir + "\\" + file;
}

// Test-only crash diagnosis: stack to stderr, minidump into the evidence directory (build tree).
inline void installCrashReporterForArgs() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto source = fs::canonical(MOTCHI_GFX_SOURCE_DIR, ec);
    const auto outRoot = source / "out";
    fs::path dumpDir;
    const auto insideOut = [&outRoot](const fs::path& p) {
        return std::mismatch(outRoot.begin(), outRoot.end(), p.begin(), p.end()).first == outRoot.end();
    };
    // Walk from the trusted root. Resolve each component before descending or creating a child.
    if (!source.empty() && fs::canonical(outRoot, ec) == outRoot && !args().outDir.empty()) {
        const auto requested = fs::absolute(args().outDir, ec).lexically_normal();
        const auto [rootEnd, firstChild] =
            std::mismatch(outRoot.begin(), outRoot.end(), requested.begin(), requested.end());
        if (!ec && rootEnd == outRoot.end()) {
            auto dir = outRoot;
            for (auto component = firstChild; component != requested.end(); ++component) {
                const auto child = dir / *component;
                auto resolved = fs::canonical(child, ec);
                if (ec && fs::create_directory(child, ec)) resolved = fs::canonical(child, ec);
                if (ec || !insideOut(resolved) || !fs::is_directory(resolved, ec)) {
                    dir.clear();
                    break;
                }
                dir = std::move(resolved);
            }
            dumpDir = std::move(dir);
        }
    }
    installCrashReporter(dumpDir);
}

// A hardware lane without a hardware adapter is a missing prerequisite (BLOCKED), never a pass.
inline void requireAdapter() {
    gfx::GpuDevice probe;
    if (!probe.create(false, nullptr, args().adapter))
        skipBlocked(args().adapter == gfx::AdapterPolicy::Warp ? "no WARP D3D12 adapter"
                                                                : "no hardware D3D12 adapter (gpu-hw lane)");
}

template <class Pred>
bool waitUntil(Pred pred, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) return pred();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

inline void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ------------------------------------------------------------------------------------------ host window

// The approved target surface: a normal top-level window owned and pumped by its own thread (as the
// standalone host's UI thread would). Surface facts are published from the real window state.
class HostWindow {
public:
    explicit HostWindow(int clientW = 960, int clientH = 540) {
        std::mutex m;
        std::condition_variable cv;
        bool ready = false;
        thread_ = std::thread([&, clientW, clientH] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof wc;
            wc.lpfnWndProc = &HostWindow::proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH));
            wc.lpszClassName = L"MotchiS02TestHost";
            RegisterClassExW(&wc);
            RECT r{0, 0, clientW, clientH};
            AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
            hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"Motchi S02 test host (owned fixture)", WS_OVERLAPPEDWINDOW,
                                    60, 60, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
            threadId_ = GetCurrentThreadId();
            if (hwnd_) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            {
                std::lock_guard l(m);
                ready = true;
            }
            cv.notify_one();
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == kRun) {
                    auto* fn = reinterpret_cast<std::function<void()>*>(msg.lParam);
                    (*fn)();
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
        });
        std::unique_lock l(m);
        cv.wait(l, [&] { return ready; });
    }
    ~HostWindow() {
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread_.join();
    }
    HostWindow(const HostWindow&) = delete;
    HostWindow& operator=(const HostWindow&) = delete;

    [[nodiscard]] HWND hwnd() const { return hwnd_; }
    [[nodiscard]] DWORD threadId() const { return threadId_; }

    // Runs `fn` on the host window's thread and waits for it.
    void run(std::function<void()> fn) {
        std::atomic<bool> done{false};
        std::function<void()> wrapped = [&] {
            fn();
            done = true;
        };
        PostThreadMessageW(threadId_, kRun, 0, reinterpret_cast<LPARAM>(&wrapped));
        waitUntil([&] { return done.load(); }, 10000);
    }

    void show(int cmd) {
        run([this, cmd] { ShowWindow(hwnd_, cmd); });
    }
    void resizeClient(int w, int h) {
        run([this, w, h] {
            RECT r{0, 0, w, h};
            AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
            SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        });
    }
    void move(int x, int y) {
        run([this, x, y] { SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); });
    }
    void destroy() {
        run([this] { DestroyWindow(hwnd_); });
    }

    // Runtime V1 surface facts of the current window state. Focus is the host's decision (tests drive it
    // explicitly instead of depending on foreground rules of the test session).
    motchi_rt_surface_info surface(uint64_t generation, bool focused, uint32_t dpiOverride = 0, int fbDelta = 0) const {
        motchi_rt_surface_info s{};
        s.struct_size = MOTCHI_RT_SURFACE_INFO_SIZE_V1_0;
        s.surface_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd_));
        s.generation = generation;
        const bool minimized = IsIconic(hwnd_) != FALSE;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        s.flags = (IsWindowVisible(hwnd_) ? MOTCHI_RT_SURFACE_VISIBLE : 0u) | (minimized ? MOTCHI_RT_SURFACE_MINIMIZED : 0u) |
                  (focused ? MOTCHI_RT_SURFACE_FOCUSED : 0u);
        if (!minimized) {
            s.client_width = static_cast<uint32_t>(rc.right - rc.left);
            s.client_height = static_cast<uint32_t>(rc.bottom - rc.top);
            if (s.client_width == 0 || s.client_height == 0) {
                s.client_width = s.client_height = 0;
                s.flags |= MOTCHI_RT_SURFACE_MINIMIZED;
            } else {
                s.framebuffer_width = static_cast<uint32_t>(static_cast<int>(s.client_width) + fbDelta);
                s.framebuffer_height = s.client_height;
            }
        }
        const UINT dpi = GetDpiForWindow(hwnd_);
        s.dpi_x = s.dpi_y = dpiOverride ? dpiOverride : (dpi ? dpi : 96);
        return s;
    }

    // Screen rectangle of the client area.
    [[nodiscard]] RECT clientScreenRect() const {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        POINT tl{0, 0};
        ClientToScreen(hwnd_, &tl);
        return RECT{tl.x, tl.y, tl.x + rc.right, tl.y + rc.bottom};
    }

private:
    static constexpr UINT kRun = WM_APP + 17;
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_CLOSE) return 0;  // the fixture closes only through destroy()/~HostWindow
        return DefWindowProcW(h, m, w, l);
    }
    std::thread thread_;
    HWND hwnd_ = nullptr;
    DWORD threadId_ = 0;
};

// ------------------------------------------------------------------------------------------ content

// Configurable content provider. Configuration is set from the test thread under a lock; the render thread
// builds draw lists that are kept between frames (the steady state does not allocate).
class TestContent final : public overlay::ContentProvider {
public:
    enum class Mode { Empty, Hud, FullViewport, Text, Many };

    void setMode(Mode m, size_t many = 0) {
        std::lock_guard l(mutex_);
        mode_ = m;
        many_ = many;
        dirty_ = true;
    }
    void setAnimateUntil(double t) {
        std::lock_guard l(mutex_);
        animateUntil_ = t;
    }
    // Runs once on the render thread inside the next build(), after the draw lists were rebuilt (fault
    // injection from the render thread).
    void onNextBuild(std::function<void()> fn) {
        std::lock_guard l(mutex_);
        nextBuild_ = std::move(fn);
    }

    // Registers render-owner cleanup. Registration closes atomically with detach(): false means teardown
    // already owns the callback boundary, so callers must not start owner-affine work afterward.
    bool onDetach(std::function<void()> fn) {
        std::lock_guard l(mutex_);
        if (detachStarted_) return false;
        detachCallbacks_.push_back(std::move(fn));
        return true;
    }

    void attach(gfx::TextSystem& text) override {
        text_ = &text;
        attached_ = true;
        renderThread_ = GetCurrentThreadId();
    }
    void surfaceChanged(const overlay::SurfaceSnapshot& s) override {
        std::lock_guard l(mutex_);
        lastSurface_ = s;
        ++surfaceChanges_;
        dirty_ = true;
    }
    overlay::ContentStatus build(const overlay::FrameContext& ctx, overlay::ContentSink& sink) override {
        std::function<void()> fn;
        Mode mode;
        size_t many;
        double animateUntil;
        bool dirty;
        {
            std::lock_guard l(mutex_);
            fn = std::move(nextBuild_);
            nextBuild_ = nullptr;
            mode = mode_;
            many = many_;
            animateUntil = animateUntil_;
            dirty = dirty_ || builtGeneration_ != ctx.surface->generation || ctx.text->generation() != atlasGen_;
            dirty_ = false;
            lastViewport_ = ctx.viewport;
            lastDpiScale_ = ctx.dpiScale;
            lastFrameGeneration_ = ctx.surface->generation;
            ++builds_;
        }
        if (dirty) rebuild(mode, many, ctx);
        if (fn) fn();  // after the CPU-side lists exist, before the renderer maps GPU memory
        if (mode == Mode::Empty) return {};
        if (mode == Mode::FullViewport) sink.requestFullViewport();
        sink.add(list_, bounds_, {}, 1.0f, mode == Mode::Text || mode == Mode::Hud ? atlasGen_ : 0);
        overlay::ContentStatus st;
        if (animateUntil > ctx.now) st.nextFrameAt = ctx.now;  // animate: next frame as soon as allowed
        return st;
    }
    void detach() noexcept override {
        std::vector<std::function<void()>> callbacks;
        {
            std::lock_guard l(mutex_);
            if (detachStarted_) return;
            detachStarted_ = true;
            callbacks.swap(detachCallbacks_);
        }
        for (auto& callback : callbacks) {
            try {
                callback();
            } catch (...) {
            }
        }
        detached_ = true;
    }

    // Observations (test thread).
    uint64_t builds() const {
        std::lock_guard l(mutex_);
        return builds_;
    }
    uint64_t surfaceChanges() const {
        std::lock_guard l(mutex_);
        return surfaceChanges_;
    }
    overlay::SurfaceSnapshot lastSurface() const {
        std::lock_guard l(mutex_);
        return lastSurface_;
    }
    Vec2 lastViewport() const {
        std::lock_guard l(mutex_);
        return lastViewport_;
    }
    float lastDpiScale() const {
        std::lock_guard l(mutex_);
        return lastDpiScale_;
    }
    uint64_t lastFrameGeneration() const {
        std::lock_guard l(mutex_);
        return lastFrameGeneration_;
    }
    bool attached() const { return attached_; }
    bool detached() const { return detached_; }
    DWORD renderThread() const { return renderThread_; }

private:
    void rebuild(Mode mode, size_t many, const overlay::FrameContext& ctx) {
        list_.clear();
        const Vec2 vp = ctx.viewport;
        switch (mode) {
            case Mode::Empty: bounds_ = {}; break;
            case Mode::Hud:
                list_.rect(RectF{12, 12, 180, 40}, Color::rgb(0x101018, 0xCC), 6);
                ctx.text->draw(list_, gfx::Font::SemiBold, 16 * ctx.dpiScale, 22, 38, "144 FPS (synthetic)",
                               Color::rgb(0x8B5CF6));
                bounds_ = RectF{12, 12, 180, 40};
                break;
            case Mode::FullViewport:
                list_.rect(RectF{0, 0, vp.x, vp.y}, Color::rgb(0x000000, 0x40));
                list_.rect(RectF{vp.x / 4, vp.y / 4, vp.x / 2, vp.y / 2}, Color::rgb(0x8B5CF6, 0xE0), 12,
                           Color::rgb(0xFFFFFF), 2);
                bounds_ = RectF{0, 0, vp.x, vp.y};
                break;
            case Mode::Text:
                list_.rect(RectF{20, 20, 300, 60}, Color::rgb(0x202020, 0xE0), 4);
                ctx.text->draw(list_, gfx::Font::Regular, 18, 30, 56, "Motchi overlay text", Color::rgb(0xFFFFFF));
                bounds_ = RectF{20, 20, 300, 60};
                break;
            case Mode::Many:
                for (size_t i = 0; i < many; ++i)
                    list_.rect(RectF{float(i % 400), float((i / 400) % 200), 1, 1}, Color::rgb(0xFFFFFF, 0x20));
                bounds_ = RectF{0, 0, 400, 200};
                break;
        }
        builtGeneration_ = ctx.surface->generation;
        atlasGen_ = ctx.text->generation();
    }

    mutable std::mutex mutex_;
    Mode mode_ = Mode::Hud;
    size_t many_ = 0;
    double animateUntil_ = 0;
    bool dirty_ = true;
    bool detachStarted_ = false;
    std::function<void()> nextBuild_;
    std::vector<std::function<void()>> detachCallbacks_;
    uint64_t builds_ = 0, surfaceChanges_ = 0, builtGeneration_ = 0, lastFrameGeneration_ = 0;
    overlay::SurfaceSnapshot lastSurface_;
    Vec2 lastViewport_;
    float lastDpiScale_ = 0;
    uint32_t atlasGen_ = 0;
    gfx::DrawList list_;
    RectF bounds_;
    gfx::TextSystem* text_ = nullptr;
    std::atomic<bool> attached_{false}, detached_{false};
    std::atomic<DWORD> renderThread_{0};
};

// ------------------------------------------------------------------------------------------ GPU observer

class TestGpuObserver final : public overlay::GpuLifecycleObserver {
public:
    void deviceCreated(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept override {
        std::lock_guard l(mutex_);
        device_ = device;
        queue_ = queue;
        ++created_;
    }
    void deviceReleasing() noexcept override {
        std::lock_guard l(mutex_);
        device_.Reset();
        queue_.Reset();
        ++releasing_;
    }
    ComPtr<ID3D12Device> device() const {
        std::lock_guard l(mutex_);
        return device_;
    }
    ComPtr<ID3D12CommandQueue> queue() const {
        std::lock_guard l(mutex_);
        return queue_;
    }
    int created() const {
        std::lock_guard l(mutex_);
        return created_;
    }
    int releasing() const {
        std::lock_guard l(mutex_);
        return releasing_;
    }
    // Real device removal (ID3D12Device5::RemoveDevice).
    bool removeDevice() const {
        ComPtr<ID3D12Device5> d5;
        ComPtr<ID3D12Device> d = device();
        if (!d || FAILED(d.As(&d5))) return false;
        d5->RemoveDevice();
        return true;
    }

private:
    mutable std::mutex mutex_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    int created_ = 0, releasing_ = 0;
};

// Blocks the overlay's GPU queue on a fence only the test signals: a real GPU stall (fence timeout / busy
// frame slots / unconfirmed retirement) without any hook in the product code.
class QueueBlocker {
public:
    bool block(ID3D12Device* device, ID3D12CommandQueue* queue) {
        if (!device || !queue) return false;
        if (!fence_ && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
        ++value_;
        return SUCCEEDED(queue->Wait(fence_.Get(), value_));
    }
    void release() {
        if (fence_) fence_->Signal(value_);
    }
    ~QueueBlocker() { release(); }

private:
    ComPtr<ID3D12Fence> fence_;
    uint64_t value_ = 0;
};

// ------------------------------------------------------------------------------------------ readiness

struct Readiness {
    std::atomic<int> calls{0};
    std::atomic<motchi_rt_status> status{-1};
    std::atomic<uint64_t> generation{0};
    std::atomic<DWORD> thread{0};
    static void MOTCHI_RT_CALL fn(void* ctx, uint64_t gen, motchi_rt_status st) {
        auto* r = static_cast<Readiness*>(ctx);
        r->status = st;
        r->generation = gen;
        r->thread = GetCurrentThreadId();
        ++r->calls;
    }
};

struct DiagnosticCapture {
    std::mutex mutex;
    std::vector<std::string> lines;
    static void MOTCHI_RT_CALL fn(void* ctx, const motchi_rt_diagnostic* d) {
        auto* c = static_cast<DiagnosticCapture*>(ctx);
        std::lock_guard l(c->mutex);
        c->lines.emplace_back(d->context.data, d->context.size);
    }
};

inline std::string traceText(const overlay::Overlay& o) {
    overlay::TraceEvent ev[overlay::Overlay::kTraceCapacity];
    const size_t n = o.trace(ev, overlay::Overlay::kTraceCapacity);
    std::string out;
    const uint64_t t0 = n ? ev[0].timeNs : 0;
    for (size_t i = 0; i < n; ++i) {
        char line[160];
        std::snprintf(line, sizeof line, "%10.3f ms  thread=%-6s  %-22s detail=%d\n",
                      static_cast<double>(ev[i].timeNs - t0) / 1e6,
                      ev[i].threadId == o.renderThreadId() ? "render" : "host", overlay::toString(ev[i].kind),
                      ev[i].detail);
        out += line;
    }
    return out;
}

inline void writeText(const std::string& file, const std::string& text) {
    const std::string p = outPath(file);
    if (p.empty()) return;
    if (FILE* f = std::fopen(p.c_str(), "wb")) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
}

}  // namespace motchi::gfxtest
