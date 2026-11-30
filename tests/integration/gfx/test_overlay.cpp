// Q04/Q15 overlay scenarios in a controlled GPU harness: a real host window on its own thread, the real
// overlay (render thread, D3D12, DirectComposition, DirectWrite) on the hardware adapter or WARP, real faults
// (RemoveDevice, GPU queue waits on a test fence, a job-object commit limit) and no hook in product code.
// Independently authored.
#include "motchi/platform/win32.h"
// windows.h first
#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../../unit/gfx/alloc_counter.h"
#include "gfx_harness.h"
#include "motchi/overlay/overlay_window.h"

using namespace motchi;
using namespace motchi::gfxtest;
using overlay::Overlay;
using overlay::OverlayCounters;
using overlay::OverlayOptions;
using overlay::TraceKind;

namespace {

std::atomic<ID3D12CommandQueue*> rejectSignalsFor{nullptr};
std::atomic<unsigned> rejectedSignals{0};

struct RejectQueueSignals {
    explicit RejectQueueSignals(ID3D12CommandQueue* queue) {
        rejectedSignals = 0;
        rejectSignalsFor = queue;
    }
    ~RejectQueueSignals() { rejectSignalsFor = nullptr; }
};

std::string countersText(const OverlayCounters& k);

// ------------------------------------------------------------------------------------------ foreground probes

// A foreground probe must live outside the overlay target's PID: the overlay keeps target-process object hooks
// (location-change/destroy), so a probe window created in the test process would deliver events to the idle
// render thread and contaminate the wake counters. The probes are therefore owned by separate helper processes
// spawned from this executable with `--foreground-probe` (see main). Each helper creates one already-visible
// top-level window and pumps messages until stopped, so bringing it to the foreground is a pure foreground
// change with no show/location side effects.

// The child process's one job: a visible top-level window in a separate PID, kept alive by its message loop.
int foregroundProbeMain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    static const wchar_t kCls[] = L"MotchiS02ForegroundProbeProcess";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);
    HWND h = CreateWindowExW(0, kCls, L"Motchi foreground probe (separate process)", WS_OVERLAPPEDWINDOW, 40, 40,
                             220, 160, nullptr, nullptr, wc.hInstance, nullptr);
    if (!h) return 2;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

// First visible top-level window owned by `pid`.
HWND childVisibleWindow(DWORD pid) {
    struct Ctx {
        DWORD pid;
        HWND found;
    } ctx{pid, nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            if (p == c->pid && IsWindowVisible(h)) {
                c->found = h;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

// One foreground probe in its own process. Spawning fails (→ ok() false) only when the child cannot start;
// foreground activation failure is reported BLOCKED by observeForeground instead.
struct ProbeProcess {
    PROCESS_INFORMATION pi{};
    HWND h = nullptr;

    ProbeProcess() {
        wchar_t exe[MAX_PATH];
        if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return;
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --foreground-probe";
        STARTUPINFOW si{};
        si.cb = sizeof si;
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
        (void)waitUntil([&] {
            h = childVisibleWindow(pi.dwProcessId);
            return h != nullptr;
        }, 5000);
    }
    ~ProbeProcess() {
        if (!pi.hProcess) return;
        PostThreadMessageW(pi.dwThreadId, WM_QUIT, 0, 0);
        if (WaitForSingleObject(pi.hProcess, 2000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    ProbeProcess(const ProbeProcess&) = delete;
    ProbeProcess& operator=(const ProbeProcess&) = delete;
    bool ok() const { return h != nullptr; }
};

// Shows and activates a probe window, then confirms the foreground transition is actually observed. Returns
// false (→ BLOCKED) when this process cannot take the foreground, so an interactive case never passes vacuously
// on a headless session.
bool observeForeground(HWND p) {
    ShowWindow(p, SW_SHOWNOACTIVATE);
    SetForegroundWindow(p);
    return waitUntil([&] { return GetForegroundWindow() == p; }, 2000);
}

// The removed system-wide foreground/minimize hook, reinstated on the render thread by the positive control.
std::atomic<unsigned> g_mutationEvents{0};    // every event the removed hook receives (broad range)
std::atomic<unsigned> g_foregroundEvents{0};  // only EVENT_SYSTEM_FOREGROUND (the transition we correlate)
// The window that last came to the foreground, as seen by the hook. Stored so the positive control can tie a
// message wake-up to B's specific EVENT_SYSTEM_FOREGROUND instead of any foreground event satisfying one wait
// and any unrelated message satisfying another.
std::atomic<HWND> g_foregroundHwnd{nullptr};
std::atomic<uint64_t> g_previousMutationMessageWakeups{0};
std::atomic<uint64_t> g_foregroundMessageWakeDelta{0};
std::atomic<Overlay*> g_mutationOverlay{nullptr};
void CALLBACK mutationWinEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG, LONG, DWORD, DWORD) {
    g_mutationEvents.fetch_add(1, std::memory_order_relaxed);
    uint64_t messageWakeups = g_previousMutationMessageWakeups.load(std::memory_order_relaxed);
    if (Overlay* ov = g_mutationOverlay.load(std::memory_order_relaxed))
        messageWakeups = ov->counters().messageWakeups;
    const uint64_t previousMessageWakeups =
        g_previousMutationMessageWakeups.exchange(messageWakeups, std::memory_order_relaxed);
    if (event == EVENT_SYSTEM_FOREGROUND) {
        g_foregroundHwnd.store(hwnd, std::memory_order_relaxed);
        g_foregroundMessageWakeDelta.store(messageWakeups - previousMessageWakeups, std::memory_order_relaxed);
        g_foregroundEvents.fetch_add(1, std::memory_order_relaxed);
    }
}

// RAII for the removed hook. The state is heap-shared and captured by value by the render-thread build()
// callbacks, so it stays valid until the fixture stops and joins the renderer even if installation or removal
// races the test's teardown. Cleanup is tied to renderer-owner teardown: install() registers a detach()
// callback the overlay runs on the render thread during teardown (before GPU retirement and thread exit), so
// the hook is released deterministically even when no further frame builds. The destructor also attempts a
// synchronous release via the build() seam for the normal path, but never depends on it.
struct MutationHook {
    struct State {
        std::atomic<HWINEVENTHOOK> hook{nullptr};
        std::atomic<bool> installed{false};
        std::atomic<bool> removed{false};
        std::atomic<DWORD> releaseThread{0};
    };
    std::shared_ptr<State> state = std::make_shared<State>();
    TestContent* content = nullptr;
    Overlay* ov = nullptr;

    MutationHook() = default;
    ~MutationHook() {
        (void)unregister();
        g_mutationOverlay = nullptr;
    }
    MutationHook(const MutationHook&) = delete;
    MutationHook& operator=(const MutationHook&) = delete;

    // Releases the hook once, on the render thread (the thread that installed it). Both the build() seam and
    // the teardown detach() reach this; a hook whose first UnhookWinEvent fails is kept for the backstop pass,
    // and any surviving hook is still removed by Windows at thread exit.
    static void releaseHook(State& s) {
        s.releaseThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
        HWINEVENTHOOK handle = s.hook.exchange(nullptr);
        if (!handle) {
            s.removed.store(true);
            return;  // failed install or already released
        }
        if (!UnhookWinEvent(handle)) {
            s.hook.store(handle);  // retry on the teardown backstop pass
            return;
        }
        s.removed.store(true);
    }

    bool install(TestContent& c, Overlay& o) {
        content = &c;
        ov = &o;
        auto s = state;
        // Tie cleanup to renderer-owner teardown before attempting the install, so the hook is released even
        // if a later build never runs (overlay stopping/stuck) or unregister() times out.
        if (!content->onDetach([s] { releaseHook(*s); })) return false;
        content->onNextBuild([s] {
            s->hook.store(SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, nullptr,
                                          &mutationWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT));
            s->installed.store(true);
        });
        ov->invalidate();
        return waitUntil([s] { return s->installed.load(); }, 5000) && state->hook.load() != nullptr;
    }
    bool unregister() {
        auto s = state;
        if (!content || !ov || s->removed.load()) return s->removed.load();
        // Best-effort synchronous release via the build() seam while the overlay is still building. Overwriting
        // a still-pending install callback here also means a late install can never fire after teardown begins.
        // A build timeout is non-fatal: the detach() cleanup registered at install releases the hook during
        // teardown.
        content->onNextBuild([s] { releaseHook(*s); });
        ov->invalidate();
        return waitUntil([s] { return s->removed.load(); }, 5000);
    }
};

struct Fixture {
    explicit Fixture(int w = 960, int h = 540) : host(w, h) {}
    HostWindow host;
    TestContent content;
    TestGpuObserver gpu;
    Readiness ready;
    DiagnosticCapture diag;
    OverlayOptions options;
    std::unique_ptr<Overlay> ov;
    uint64_t gen = 0;

    bool start() {
        requireAdapter();
        options.target = host.hwnd();
        options.content = &content;
        options.adapter = args().adapter;
        options.readiness = &Readiness::fn;
        options.readinessContext = &ready;
        options.diagnostic = &DiagnosticCapture::fn;
        options.diagnosticContext = &diag;
        options.gpuObserver = &gpu;
        // Diagnosis aid: MOTCHI_TEST_D3D12_DEBUG=1 enables the D3D12 debug layer (if installed) for the run.
        options.debugLayer = std::getenv("MOTCHI_TEST_D3D12_DEBUG") != nullptr;
        if (Overlay::create(options, ov) != MOTCHI_RT_OK) return false;
        if (ov->start(1) != MOTCHI_RT_PENDING) return false;
        return waitUntil([&] { return ready.calls.load() == 1; }, 15000) && ready.status.load() == MOTCHI_RT_OK;
    }
    motchi_rt_status publish(bool focused = true, uint32_t dpi = 0, int fbDelta = 0) {
        const motchi_rt_surface_info s = host.surface(++gen, focused, dpi, fbDelta);
        return ov->surfaceChanged(&s);
    }
    OverlayCounters c() const { return ov->counters(); }
    bool waitPresents(uint64_t atLeast, int ms = 5000) {
        return waitUntil([&] { return c().presents >= atLeast; }, ms);
    }
    bool overlayVisible() const { return ov->window() && IsWindowVisible(ov->window()); }
    motchi_rt_status stop(int ms = 20000) {
        ov->requestStop(MOTCHI_RT_STOP_SURFACE_CLOSING);
        motchi_rt_stop_status st{};
        motchi_rt_status r = MOTCHI_RT_PENDING;
        waitUntil(
            [&] {
                st.struct_size = sizeof st;
                r = ov->pollStop(&st);
                return r == MOTCHI_RT_OK;
            },
            ms);
        return r;
    }
    ~Fixture() {
        if (failures() != failuresAtStart) {
            dumpDiagnostics();
            if (std::getenv("MOTCHI_TEST_THREAD_STACKS")) dumpOtherThreadStacks();
        }
        if (ov && !ov->destroyPermitted()) stop();
    }
    // On a failed case: the overlay's diagnostics and counters go to stderr (test evidence for triage).
    void dumpDiagnostics() {
        std::lock_guard l(diag.mutex);
        std::fprintf(stderr, "--- overlay diagnostics (%zu) ---\n", diag.lines.size());
        for (const auto& line : diag.lines) std::fprintf(stderr, "  %s\n", line.c_str());
        if (ov) std::fprintf(stderr, "%s", countersText(ov->counters()).c_str());
    }
    const int failuresAtStart = failures();
};

TEST_CASE("mutation-hook-detach-cleans-dequeued-install") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));

    MutationHook hook;
    REQUIRE(hook.install(f.content, *f.ov));  // the render owner consumed the install build callback
    const auto state = hook.state;
    const DWORD owner = f.ov->renderThreadId();
    CHECK(state->hook.load() != nullptr);
    CHECK(state->releaseThread.load() == 0);

    // Simulate assertion unwind after the build callback has been dequeued. No later build is needed for
    // cleanup: provider detach owns it and runs before GPU retirement on the same render thread.
    CHECK(f.stop() == MOTCHI_RT_OK);
    CHECK(state->removed.load());
    CHECK(state->hook.load() == nullptr);
    CHECK(state->releaseThread.load() == owner);
}

RECT windowRect(HWND h) {
    RECT r{};
    GetWindowRect(h, &r);
    return r;
}

// Process.MainWindowHandle (.NET): the first visible top-level window of the process without an owner.
HWND emulatedMainWindow() {
    struct Ctx {
        DWORD pid;
        HWND found;
    } ctx{GetCurrentProcessId(), nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c->pid || GetWindow(h, GW_OWNER) != nullptr || !IsWindowVisible(h)) return TRUE;
            c->found = h;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::vector<TraceKind> teardownKinds(const Overlay& o, std::vector<overlay::TraceEvent>* events = nullptr) {
    overlay::TraceEvent ev[Overlay::kTraceCapacity];
    const size_t n = o.trace(ev, Overlay::kTraceCapacity);
    std::vector<TraceKind> kinds;
    bool started = false;
    for (size_t i = 0; i < n; ++i) {
        if (ev[i].kind == TraceKind::StopRequested) started = true;
        if (!started) continue;
        kinds.push_back(ev[i].kind);
        if (events) events->push_back(ev[i]);
    }
    return kinds;
}

std::string countersText(const OverlayCounters& k) {
    char b[2048];
    std::snprintf(b, sizeof b,
                  "wakeups=%llu selfWakeups=%llu messageWakeups=%llu renders=%llu presents=%llu frameRequests=%llu coalescedRequests=%llu staleRequests=%llu\n"
                  "surfaceGenerations=%llu busySkips=%llu gpuStallWarnings=%llu surfaceCreates=%llu surfaceResizes=%llu\n"
                  "surfaceReleases=%llu surfaceRecreations=%llu deviceCreates=%llu deviceLosses=%llu\n"
                  "deviceRecoveryAttempts=%llu deviceRecoveryFailures=%llu outOfMemory=%llu renderErrors=%llu\n"
                  "providerErrors=%llu providerPasses=%llu staleEntriesSkipped=%llu sinkDrops=%llu hides=%llu\n"
                  "closeRequestsIgnored=%llu showsSuppressed=%llu gpuBlockingWaits=%llu gpuWaitTimeouts=%llu\n"
                  "quarantineWaits=%llu lastDrawCalls=%u lastInstances=%u state=%u disabled=%d adapterSoftware=%d\n"
                  "adapterDrivesTargetMonitor=%d surfaceCapacity=%ux%u removedDeviceRetirements=%llu\n",
                  (unsigned long long)k.wakeups, (unsigned long long)k.selfWakeups, (unsigned long long)k.messageWakeups,
                  (unsigned long long)k.renders, (unsigned long long)k.presents, (unsigned long long)k.frameRequests,
                  (unsigned long long)k.coalescedRequests,
                  (unsigned long long)k.staleRequests, (unsigned long long)k.surfaceGenerations,
                  (unsigned long long)k.busySkips, (unsigned long long)k.gpuStallWarnings,
                  (unsigned long long)k.surfaceCreates, (unsigned long long)k.surfaceResizes,
                  (unsigned long long)k.surfaceReleases, (unsigned long long)k.surfaceRecreations,
                  (unsigned long long)k.deviceCreates, (unsigned long long)k.deviceLosses,
                  (unsigned long long)k.deviceRecoveryAttempts, (unsigned long long)k.deviceRecoveryFailures,
                  (unsigned long long)k.outOfMemory, (unsigned long long)k.renderErrors,
                  (unsigned long long)k.providerErrors, (unsigned long long)k.providerPasses,
                  (unsigned long long)k.staleEntriesSkipped, (unsigned long long)k.sinkDrops,
                  (unsigned long long)k.hides, (unsigned long long)k.closeRequestsIgnored,
                  (unsigned long long)k.showsSuppressed, (unsigned long long)k.gpuBlockingWaits,
                  (unsigned long long)k.gpuWaitTimeouts, (unsigned long long)k.quarantineWaits, k.lastDrawCalls,
                  k.lastInstances, k.state, k.disabled ? 1 : 0, k.adapterSoftware ? 1 : 0,
                  k.adapterDrivesTargetMonitor ? 1 : 0, k.surfaceCapacityWidth, k.surfaceCapacityHeight,
                  (unsigned long long)k.removedDeviceRetirements);
    return b;
}

}  // namespace

// The test executable supplies this symbol instead of the static library's queue_signal.cpp.
namespace motchi::gfx {
HRESULT signalQueue(ID3D12CommandQueue& queue, ID3D12Fence& fence, uint64_t value) {
    if (&queue == rejectSignalsFor.load()) {
        ++rejectedSignals;
        return E_FAIL;
    }
    return queue.Signal(&fence, value);
}
}  // namespace motchi::gfx

// ------------------------------------------------------------------------------------------ lifecycle

TEST_CASE("ready") {
    Fixture f;
    REQUIRE(f.start());
    CHECK(f.ready.calls == 1);
    CHECK(f.ready.generation == 1);
    CHECK(f.ready.thread == f.ov->renderThreadId());
    CHECK(f.ready.thread != GetCurrentThreadId() && f.ready.thread != f.host.threadId());
    CHECK(f.ov->state() == MOTCHI_RT_STATE_READY);
    CHECK(f.content.attached() && f.content.renderThread() == f.ov->renderThreadId());
    const OverlayCounters k = f.c();
    CHECK(k.deviceCreates == 1);
    CHECK(k.adapterSoftware == (args().adapter == gfx::AdapterPolicy::Warp));
    if (args().adapter == gfx::AdapterPolicy::Hardware) CHECK(k.adapterDrivesTargetMonitor);
    CHECK(f.ov->start(2) == MOTCHI_RT_E_WRONG_STATE);
    CHECK(f.stop() == MOTCHI_RT_OK);
    CHECK(f.ready.calls == 1);  // exactly once
}

TEST_CASE("window-identity") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HWND w = f.ov->window();
    REQUIRE(w != nullptr);
    CHECK(GetWindow(w, GW_OWNER) == f.host.hwnd());
    const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    CHECK((ex & WS_EX_TOOLWINDOW) && (ex & WS_EX_NOACTIVATE) && (ex & WS_EX_TRANSPARENT) &&
          (ex & WS_EX_NOREDIRECTIONBITMAP) && (ex & WS_EX_LAYERED));
    CHECK(!(ex & WS_EX_TOPMOST));
    CHECK(!(ex & WS_EX_APPWINDOW));
    DWORD affinity = 0xFFFFFFFF;
    CHECK(GetWindowDisplayAffinity(w, &affinity) && affinity == WDA_NONE);  // normal capture visibility
    DWORD pid = 0;
    CHECK(GetWindowThreadProcessId(w, &pid) == f.ov->renderThreadId());
    CHECK(f.overlayVisible());
    // The overlay sits over the target's client area (HUD region inside it).
    const RECT client = f.host.clientScreenRect(), wr = windowRect(w);
    CHECK(wr.left >= client.left && wr.top >= client.top && wr.right <= client.right && wr.bottom <= client.bottom);
}

TEST_CASE("main-window-selection") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    REQUIRE(f.overlayVisible());
    // A visible overlay is never a main-window candidate (02G: Process.CloseMainWindow picked it).
    CHECK(emulatedMainWindow() == f.host.hwnd());
    CHECK(GetAncestor(f.ov->window(), GA_ROOTOWNER) == f.host.hwnd());
}

TEST_CASE("external-wm-close") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HWND w = f.ov->window();
    CHECK(SendMessageW(w, WM_CLOSE, 0, 0) == 0);
    CHECK(PostMessageW(w, WM_CLOSE, 0, 0));
    SendMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0);  // DefWindowProc turns this into WM_CLOSE
    CHECK(waitUntil([&] { return f.c().closeRequestsIgnored >= 3; }, 3000));
    CHECK(IsWindow(w));
    CHECK(!f.c().disabled);
    // Rendering continues on the same window.
    const uint64_t before = f.c().presents;
    f.ov->invalidate();
    CHECK(f.waitPresents(before + 1));
    CHECK(f.ov->window() == w && IsWindow(w));
    CHECK(f.stop() == MOTCHI_RT_OK);
    CHECK(!IsWindow(w));  // only the overlay's own stop destroys it
}

// ------------------------------------------------------------------------------------------ scheduling (Q15)

TEST_CASE("coalescing-and-idle") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(300);  // settle
    const OverlayCounters a = f.c();
    for (int i = 0; i < 1000; ++i) CHECK(f.ov->requestFrame(f.gen) == MOTCHI_RT_OK);
    CHECK(f.waitPresents(a.presents + 1));
    sleepMs(300);
    const OverlayCounters b = f.c();
    CHECK(b.frameRequests - a.frameRequests == 1000);
    CHECK(b.presents - a.presents >= 1 && b.presents - a.presents <= 3);  // 1000 requests, at most a few frames
    CHECK(b.coalescedRequests - a.coalescedRequests >= 990);
    CHECK(f.ov->requestFrame(f.gen - 1) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(f.ov->requestFrame(0) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(f.c().staleRequests == b.staleRequests + 2);
    // Settled: a full second with no request renders or wakes nothing. The idle guarantee is "no idle polling":
    // the overlay must not arm its own timer/scheduler, and a message (including one from a reintroduced broad
    // WinEvent hook) must not wake the render thread. Zero frames/presents/wakeups does not mean zero CPU cost:
    // the render thread still waits on its handles. The Q15 evidence below records total wakeups and their
    // self/message split; the interactive foreground lane separately checks a real unrelated transition.
    const OverlayCounters s0 = f.c();
    sleepMs(1000);
    const OverlayCounters s1 = f.c();
    CHECK(s1.renders == s0.renders);
    CHECK(s1.presents == s0.presents);
    CHECK(s1.selfWakeups == s0.selfWakeups);
    CHECK(s1.messageWakeups == s0.messageWakeups);
    CHECK(s1.wakeups == s0.wakeups);
    char line[320];
    std::snprintf(line, sizeof line,
                  "settled 1000 ms: total wakeups %llu (self %llu + message %llu), renders %llu, presents %llu; burst of 1000 requests -> %llu presents, %llu coalesced\n",
                  (unsigned long long)(s1.wakeups - s0.wakeups),
                  (unsigned long long)(s1.selfWakeups - s0.selfWakeups),
                  (unsigned long long)(s1.messageWakeups - s0.messageWakeups),
                  (unsigned long long)(s1.renders - s0.renders), (unsigned long long)(s1.presents - s0.presents),
                  (unsigned long long)(b.presents - a.presents), (unsigned long long)(b.coalescedRequests - a.coalescedRequests));
    std::printf("%s", line);
    writeText("q15-idle-" + args().adapterName + ".txt", std::string(line) + countersText(s1));
}

// A notification delivered to the render thread while the overlay is idle is an external message wake-up, not
// self-initiated work: it must be counted separately (messageWakeups), never as a self wake-up, and must render
// and present nothing. This is the deterministic seam for the intermittent idle failure: the overlay used to
// subscribe to system-wide WinEvents, so any unrelated window activity woke the idle render thread and bumped
// the single wakeups counter, breaking "an idle overlay does not wake".
TEST_CASE("idle-message-wakeup-counted-separately") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(300);  // settle: tracking installed, scheduler idle
    const HWND w = f.ov->window();
    REQUIRE(w != nullptr);
    const OverlayCounters s0 = f.c();
    PostMessageW(w, WM_NULL, 0, 0);  // a benign external notification
    REQUIRE(waitUntil([&] { return f.c().messageWakeups > s0.messageWakeups; }, 2000));
    const OverlayCounters s1 = f.c();
    CHECK(s1.renders == s0.renders);
    CHECK(s1.presents == s0.presents);
    CHECK(s1.selfWakeups == s0.selfWakeups);
    CHECK(s1.messageWakeups >= s0.messageWakeups + 1);
    CHECK(s1.wakeups == s0.wakeups + (s1.messageWakeups - s0.messageWakeups));
}

// The overlay must ignore an unrelated window coming to the foreground: focus and minimize are host-driven via
// the surface snapshot, so a system-wide foreground change must not wake the idle render thread at all. This
// is the interactive lane: the transition is observed between two unrelated windows, and the case reports
// BLOCKED when foreground activation is unavailable rather than passing vacuously. The total-wakeup assertion
// here is the targeted OD-09 idle-overhead check (an external message wake still counts, even though it does
// no render/present work).
TEST_CASE("idle-ignores-unrelated-foreground") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(300);  // settle: tracking installed, scheduler idle

    // Probes live in separate processes (outside the overlay target's PID) and are already visible, so their
    // creation cannot fire a foreground transition before the baseline and the retained target-process object
    // hooks never see them.
    ProbeProcess a, b;
    REQUIRE(a.ok() && b.ok());

    // Establish probe A as foreground first, so the only change during the sample is the A → B transition.
    if (!observeForeground(a.h)) skipBlocked("foreground activation unavailable");
    sleepMs(300);  // let A's own foreground transition settle before the baseline
    const OverlayCounters s0 = f.c();

    if (!observeForeground(b.h)) skipBlocked("foreground activation unavailable between unrelated windows");

    sleepMs(400);  // same observation window as the mutation control
    const OverlayCounters s1 = f.c();
    CHECK(s1.renders == s0.renders);
    CHECK(s1.presents == s0.presents);
    CHECK(s1.selfWakeups == s0.selfWakeups);        // never self-wakes
    CHECK(s1.messageWakeups == s0.messageWakeups);  // no message delivered to the idle render thread
    CHECK(s1.wakeups == s0.wakeups);                // an unrelated foreground change does not wake the overlay at all
}

// Positive control for idle-ignores-unrelated-foreground: restoring only the removed system-wide
// foreground/minimize hook must make the idle render thread wake on an unrelated foreground change. If this
// mutation does not wake the overlay, the foreground stimulus is too weak and the idle test would pass
// vacuously. The specific EVENT_SYSTEM_FOREGROUND of the A → B transition is correlated with the message
// wake-up delta, so unrelated events in the broad hook range cannot satisfy the wait.
TEST_CASE("old-hook-mutation-wakes-idle") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));

    // Install the removed hook from the render thread: out-of-context WinEvent callbacks are delivered to the
    // thread that installed the hook, and that thread's MsgWaitForMultipleObjectsEx counts the delivery as a
    // message wake-up — the exact idle wake the product no longer subscribes to. MutationHook keeps the state
    // alive through join and unregisters on the render thread on every exit.
    g_mutationEvents = 0;
    g_foregroundEvents = 0;
    g_foregroundHwnd = nullptr;
    g_previousMutationMessageWakeups = 0;
    g_foregroundMessageWakeDelta = 0;
    MutationHook hook;
    g_mutationOverlay = f.ov.get();
    REQUIRE(hook.install(f.content, *f.ov));
    sleepMs(300);  // settle again

    ProbeProcess a, b;
    REQUIRE(a.ok() && b.ok());

    // Establish A first, then sample: the only change during the sample is the A → B foreground transition.
    if (!observeForeground(a.h)) skipBlocked("foreground activation unavailable");
    sleepMs(300);  // let A's own foreground transition settle before the baseline
    const unsigned fg0 = g_foregroundEvents.load();
    const unsigned events0 = g_mutationEvents.load();
    const OverlayCounters s0 = f.c();
    g_previousMutationMessageWakeups = s0.messageWakeups;

    if (!observeForeground(b.h)) skipBlocked("foreground activation unavailable between unrelated windows");

    // The callback runs on the render thread after MsgWaitForMultipleObjectsEx counted the message wake. Match
    // B's exact HWND and require it to be the only broad-hook event after the baseline. Its per-callback delta
    // must be exactly one, so an earlier/coalesced callback cannot lend its cumulative count to B.
    const bool correlated = waitUntil(
        [&] {
            return g_foregroundEvents.load() == fg0 + 1 && g_mutationEvents.load() == events0 + 1 &&
                   g_foregroundHwnd.load() == b.h && g_foregroundMessageWakeDelta.load() == 1;
        },
        400);
    REQUIRE(correlated);
    const OverlayCounters s1 = f.c();
    CHECK(s1.messageWakeups == s0.messageWakeups + 1);  // this exact WinEvent produced this message wait return
    CHECK(s1.wakeups > s0.wakeups);                // the unchanged negative assertion fails under this mutation
    CHECK(s1.renders == s0.renders);
    CHECK(s1.presents == s0.presents);
    CHECK(s1.selfWakeups == s0.selfWakeups);
    CHECK(hook.unregister());  // timeout is a test failure; detach remains the render-owner cleanup backstop
    g_mutationOverlay = nullptr;
}

// The inherited partial-registration defect: if the location hook fails but the destroy hook succeeds,
// tracking() must still report true, and disable must clear the surviving destroy hook and the thread-local
// route instead of early-returning and leaking both.
TEST_CASE("overlay-window-partial-registration-cleared") {
    HWND target = CreateWindowExW(0, L"STATIC", L"Motchi tracking target", WS_OVERLAPPED, 0, 0, 120, 120,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    REQUIRE(target != nullptr);
    overlay::OverlayWindow ow;
    REQUIRE(ow.create(target, nullptr));
    ow.setTracking(true);
    REQUIRE(ow.tracking());
    REQUIRE(ow.hookSlot(0) != nullptr);
    REQUIRE(ow.hookSlot(1) != nullptr);

    // Simulate "location registration failed, destroy registration succeeded".
    REQUIRE(ow.clearHookSlot(0));  // Windows confirmed the simulated failed slot is deregistered
    CHECK(ow.hookSlot(0) == nullptr);
    CHECK(ow.hookSlot(1) != nullptr);
    CHECK(ow.tracking());  // the surviving hook still counts as tracking (old code returned false here)

    // Disable must clear the surviving hook and the route even though the location slot is null.
    CHECK(ow.setTracking(false));  // Windows confirmed the surviving handle was deregistered
    CHECK(ow.hookSlot(0) == nullptr);
    CHECK(ow.hookSlot(1) == nullptr);  // old code early-returned and left this live
    CHECK(!ow.tracking());
    CHECK(!ow.trackedForTest());  // the render-thread route was cleared, not just the handle slots

    // Re-enable installs both hooks again without leaking the prior handle.
    ow.setTracking(true);
    CHECK(ow.hookSlot(0) != nullptr);
    CHECK(ow.hookSlot(1) != nullptr);
    CHECK(ow.tracking());

    ow.destroy();
    CHECK(!ow.tracking());
    CHECK(ow.hookSlot(0) == nullptr && ow.hookSlot(1) == nullptr);
    DestroyWindow(target);
}

TEST_CASE("frame-rate-limit-and-animation") {
    Fixture f;
    f.options.frameRateLimit = 30;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    const OverlayCounters a = f.c();
    f.content.setAnimateUntil(core::Clock::seconds() + 1.0);
    f.ov->invalidate();
    sleepMs(1300);
    const OverlayCounters b = f.c();
    const uint64_t frames = b.presents - a.presents;
    CHECK(frames >= 15 && frames <= 33);  // ~30 FPS for 1 s, never above the limit
    sleepMs(300);
    const OverlayCounters c0 = f.c();
    sleepMs(500);
    CHECK(f.c().presents == c0.presents);  // animation finished: no idle frames
    std::printf("animation 1 s at 30 FPS limit: %llu frames\n", (unsigned long long)frames);
}

TEST_CASE("no-allocations-after-warmup") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    for (int i = 0; i < 10; ++i) {  // warmup
        const uint64_t p = f.c().presents;
        f.ov->invalidate();
        REQUIRE(f.waitPresents(p + 1));
    }
    const unsigned long long before = allocations();
    for (int i = 0; i < 120; ++i) {
        const uint64_t p = f.c().presents;
        f.ov->invalidate();
        REQUIRE(f.waitPresents(p + 1));
    }
    const unsigned long long after = allocations();
    CHECK(after == before);
    std::printf("120 steady-state frames: %llu operator-new allocations (process-wide)\n", after - before);
}

// ------------------------------------------------------------------------------------------ surface (Q04)

TEST_CASE("focus") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish(true) == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    REQUIRE(f.overlayVisible());
    REQUIRE(f.publish(false) == MOTCHI_RT_OK);
    CHECK(waitUntil([&] { return !f.overlayVisible(); }, 3000));
    const OverlayCounters a = f.c();
    f.ov->invalidate();
    sleepMs(200);
    CHECK(f.c().presents == a.presents);  // nothing drawn while unfocused
    CHECK(!f.content.lastSurface().focused());
    REQUIRE(f.publish(true) == MOTCHI_RT_OK);
    CHECK(f.waitPresents(a.presents + 1));
    CHECK(f.overlayVisible());
}

TEST_CASE("minimize-restore") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    f.host.show(SW_MINIMIZE);
    REQUIRE(IsIconic(f.host.hwnd()));
    REQUIRE(f.publish(false) == MOTCHI_RT_OK);  // minimized: 0x0 and MINIMIZED
    CHECK(waitUntil([&] { return f.content.lastSurface().minimized(); }, 3000));
    CHECK(waitUntil([&] { return !f.overlayVisible(); }, 3000));
    const uint64_t p = f.c().presents;
    f.host.show(SW_RESTORE);
    sleepMs(150);
    // The owner's restore must not re-show the overlay before the overlay itself draws a fresh frame.
    CHECK(f.c().presents == p);
    CHECK(!f.overlayVisible());
    REQUIRE(f.publish(true) == MOTCHI_RT_OK);
    CHECK(f.waitPresents(p + 1));
    CHECK(waitUntil([&] { return f.overlayVisible(); }, 3000));
}

TEST_CASE("maximize-resize") {
    Fixture f(800, 450);
    f.content.setMode(TestContent::Mode::FullViewport);
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    auto matchesClient = [&] {
        const RECT c = f.host.clientScreenRect(), w = windowRect(f.ov->window());
        return EqualRect(&c, &w) != FALSE;
    };
    CHECK(waitUntil(matchesClient, 3000));
    const struct {
        int cmd, w, h;
    } steps[] = {{SW_MAXIMIZE, 0, 0}, {SW_RESTORE, 0, 0}, {-1, 1280, 720}, {-1, 640, 360}, {-1, 1024, 600}};
    for (const auto& s : steps) {
        if (s.cmd >= 0) f.host.show(s.cmd);
        else f.host.resizeClient(s.w, s.h);
        const uint64_t p = f.c().presents;
        REQUIRE(f.publish() == MOTCHI_RT_OK);
        CHECK(f.waitPresents(p + 1));
        CHECK(waitUntil(matchesClient, 3000));
        const motchi_rt_surface_info si = f.host.surface(0, true);
        CHECK(f.content.lastViewport() == Vec2(float(si.client_width), float(si.client_height)));
        const OverlayCounters k = f.c();
        CHECK(k.surfaceCapacityWidth >= si.client_width && k.surfaceCapacityHeight >= si.client_height);
    }
    CHECK(f.c().surfaceResizes >= 1);  // buffers grew after a confirmed idle wait
    // Moving the target re-places the overlay without a new generation.
    f.host.move(120, 90);
    CHECK(waitUntil(matchesClient, 3000));
}

TEST_CASE("dpi-change") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish(true, 96) == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    CHECK(f.content.lastDpiScale() == 1.0f);
    for (uint32_t dpi : {120u, 144u, 192u, 96u}) {
        const uint64_t p = f.c().presents;
        REQUIRE(f.publish(true, dpi) == MOTCHI_RT_OK);
        CHECK(f.waitPresents(p + 1));
        CHECK(waitUntil([&] { return f.content.lastFrameGeneration() == f.gen; }, 3000));
        CHECK(f.content.lastDpiScale() == static_cast<float>(dpi) / 96.0f);
    }
}

TEST_CASE("framebuffer-tolerance") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish(true, 0, 1) == MOTCHI_RT_OK);  // 26.3 borderless: client one pixel wider
    REQUIRE(f.waitPresents(1));
    const motchi_rt_surface_info si = f.host.surface(0, true);
    CHECK(f.content.lastViewport().x == float(si.client_width));  // mapped from the client size
    const uint64_t accepted = f.gen;
    CHECK(f.publish(true, 0, 3) == MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT);
    CHECK(f.ov->currentSurfaceGeneration() == accepted);
    motchi_rt_surface_info wrong = f.host.surface(++f.gen, true);
    wrong.surface_handle ^= 0x10;
    CHECK(f.ov->surfaceChanged(&wrong) == MOTCHI_RT_E_SURFACE_MISMATCH);
    motchi_rt_surface_info stale = f.host.surface(accepted, true);
    CHECK(f.ov->surfaceChanged(&stale) == MOTCHI_RT_E_STALE_GENERATION);
}

TEST_CASE("surface-release-recreate") {
    Fixture f;
    f.options.surfaceRetainSeconds = 0.25;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    f.content.setMode(TestContent::Mode::Empty);
    f.ov->invalidate();
    CHECK(waitUntil([&] { return !f.overlayVisible(); }, 3000));
    CHECK(waitUntil([&] { return f.c().surfaceReleases >= 1; }, 3000));  // hidden swap chain released
    const OverlayCounters a = f.c();
    f.content.setMode(TestContent::Mode::Text);
    f.ov->invalidate();
    CHECK(f.waitPresents(a.presents + 1));
    CHECK(f.c().surfaceCreates == a.surfaceCreates + 1);  // recreated on demand
    CHECK(f.overlayVisible());
}

// ------------------------------------------------------------------------------------------ faults (Q04)

TEST_CASE("device-removed-while-rendering") {
    Fixture f;
    f.content.setMode(TestContent::Mode::Text);
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    f.content.onNextBuild([&] { f.gpu.removeDevice(); });
    f.ov->invalidate();
    CHECK(waitUntil([&] { return f.c().deviceLosses == 1; }, 5000));
    CHECK(waitUntil([&] { return f.c().deviceCreates == 2; }, 10000));
    const uint64_t p = f.c().presents;
    f.ov->invalidate();
    CHECK(f.waitPresents(p + 1, 10000));
    CHECK(!f.c().disabled);
    CHECK(f.gpu.created() == 2 && f.gpu.releasing() == 1);
    CHECK(f.ov->state() == MOTCHI_RT_STATE_READY);
    writeText("q04-device-removed-" + args().adapterName + "-trace.txt", traceText(*f.ov) + countersText(f.c()));
}

TEST_CASE("device-removed-while-idle") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(200);
    const uint64_t renders = f.c().renders;
    REQUIRE(f.gpu.removeDevice());  // from the test thread while the overlay sleeps
    CHECK(waitUntil([&] { return f.c().deviceLosses == 1; }, 5000));  // removed event, no frame needed
    CHECK(waitUntil([&] { return f.c().deviceCreates == 2; }, 10000));
    CHECK(f.waitPresents(2, 10000));  // the recovered device repaints the last content
    CHECK(f.c().removedDeviceRetirements == 1);  // the removed device's objects were retired, not freed at once
    CHECK(f.c().renders > renders);
}

TEST_CASE("busy-fence-timeout") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    QueueBlocker blocker;
    {
        auto device = f.gpu.device();
        auto queue = f.gpu.queue();
        REQUIRE(blocker.block(device.Get(), queue.Get()));
    }
    // Two more frames fill both frame slots behind the blocked queue; then slots are busy.
    for (int i = 0; i < 40; ++i) {
        f.ov->invalidate();
        sleepMs(15);
    }
    const OverlayCounters a = f.c();
    CHECK(a.busySkips >= 1);
    CHECK(a.gpuWaitTimeouts >= 1);
    sleepMs(200);
    const OverlayCounters b = f.c();
    CHECK(b.presents <= a.presents + 1);  // nothing reuses a slot the GPU still owns
    CHECK(b.deviceLosses == 0);           // a slow GPU is not a lost device
    blocker.release();
    f.ov->invalidate();
    CHECK(f.waitPresents(b.presents + 1, 5000));
    CHECK(f.c().deviceLosses == 0 && !f.c().disabled);
    std::printf("busy: %llu skips, %llu fence wait timeouts while blocked\n", (unsigned long long)a.busySkips,
                (unsigned long long)a.gpuWaitTimeouts);
}

TEST_CASE("resize-while-gpu-busy") {
    Fixture f(320, 180);
    f.content.setMode(TestContent::Mode::FullViewport);
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    const OverlayCounters before = f.c();
    QueueBlocker blocker;
    REQUIRE(blocker.block(f.gpu.device().Get(), f.gpu.queue().Get()));
    // Grow within the display: the window manager caps windows at the screen size (hosted runners use small
    // displays), so the target is the size the host actually publishes, which must exceed the buffers.
    f.host.resizeClient(960, 540);
    const uint32_t target = f.host.surface(0, true).client_width;
    REQUIRE(target > before.surfaceCapacityWidth);
    const uint64_t p = f.c().presents;
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    // Observe the blocked resize attempt before sampling counters, even on a slow runner.
    REQUIRE(waitUntil([&] { return f.c().busySkips > before.busySkips; }, 5000));
    const OverlayCounters stalled = f.c();
    CHECK(stalled.surfaceCapacityWidth == before.surfaceCapacityWidth);
    CHECK(stalled.busySkips >= 1);
    CHECK(stalled.presents == p);
    CHECK(stalled.surfaceResizes == before.surfaceResizes);
    CHECK(stalled.surfaceCreates == before.surfaceCreates);
    blocker.release();
    CHECK(f.waitPresents(p + 1, 5000));
    CHECK(f.c().surfaceCapacityWidth >= target);  // the presented frame used grown buffers
}

TEST_CASE("bounded-device-recovery") {
    Fixture f;
    f.options.recovery.maxDeviceLosses = 2;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    for (int i = 1; i <= 3; ++i) {
        REQUIRE(waitUntil([&] { return f.gpu.device() != nullptr; }, 10000));
        {
            struct StalledFrame {
                QueueBlocker blocker;
                std::atomic<uint64_t> presentsBeforeSubmit{0};
            };
            auto stall = std::make_shared<StalledFrame>();
            f.content.onNextBuild([&f, stall] {
                if (stall->blocker.block(f.gpu.device().Get(), f.gpu.queue().Get()))
                    stall->presentsBeforeSubmit = f.c().presents;
            });
            f.ov->invalidate();
            // The render thread inserts the queue wait before submitting this frame.
            REQUIRE(waitUntil([&] {
                const uint64_t p = stall->presentsBeforeSubmit.load();
                return p != 0 && f.c().presents > p;
            }, 5000));
            REQUIRE(f.gpu.removeDevice());
        }
        REQUIRE(waitUntil([&] { return f.c().deviceLosses == static_cast<uint64_t>(i); }, 5000));
        if (i < 3) REQUIRE(waitUntil([&] { return f.c().deviceCreates == static_cast<uint64_t>(i + 1); }, 10000));
    }
    CHECK(waitUntil([&] { return f.c().disabled; }, 3000));
    CHECK(f.ov->state() == MOTCHI_RT_STATE_FAILED);
    sleepMs(300);
    const OverlayCounters a = f.c();
    CHECK(a.deviceCreates == 3);  // no fourth device: recovery is bounded
    f.ov->invalidate();
    sleepMs(300);
    CHECK(f.c().renders == a.renders && f.c().deviceCreates == 3);
    CHECK(!f.overlayVisible());
    CHECK(f.stop() == MOTCHI_RT_OK);  // a disabled overlay still stops cleanly
    overlay::TraceEvent events[Overlay::kTraceCapacity];
    const size_t n = f.ov->trace(events, Overlay::kTraceCapacity);
    std::vector<overlay::TraceEvent> lifecycle;
    for (size_t i = 0; i < n; ++i) {
        const auto kind = events[i].kind;
        if (kind == TraceKind::DeviceCreated || kind == TraceKind::RemovedDeviceRetired ||
            kind == TraceKind::RetiredGpuReleased)
            lifecycle.push_back(events[i]);
    }
    REQUIRE(lifecycle.size() == 9);
    const uint64_t graceNs = static_cast<uint64_t>(f.options.removedDeviceRetireMs) * 1000000;
    for (size_t i = 0; i < lifecycle.size(); i += 3) {
        CHECK(lifecycle[i].kind == TraceKind::DeviceCreated);
        CHECK(lifecycle[i + 1].kind == TraceKind::RemovedDeviceRetired);
        CHECK(lifecycle[i + 2].kind == TraceKind::RetiredGpuReleased);
        CHECK(lifecycle[i + 2].timeNs >= lifecycle[i + 1].timeNs + graceNs);
    }
    CHECK(f.c().removedDeviceRetirements == 3);
    writeText("q15-bounded-recovery-" + args().adapterName + ".txt", traceText(*f.ov) + countersText(a));
}

TEST_CASE("failed-submit-signal") {
    Fixture f;
    f.options.teardownWaitMs = 100;
    f.options.quiescenceTimeoutMs = 300;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    QueueBlocker blocker;
    const auto queue = f.gpu.queue();
    {
        const auto device = f.gpu.device();
        ComPtr<ID3D12Fence> beforeStall;
        REQUIRE(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&beforeStall))));
        REQUIRE(SUCCEEDED(queue->Signal(beforeStall.Get(), 1)));
        REQUIRE(waitUntil([&] { return beforeStall->GetCompletedValue() == 1; }, 5000));
        REQUIRE(blocker.block(device.Get(), queue.Get()));
    }
    {
        RejectQueueSignals reject(queue.Get());
        f.ov->invalidate();
        // The renderer queued commands, then both its frame signal and the retirement signal failed.
        REQUIRE(waitUntil([&] { return rejectedSignals.load() >= 2; }, 5000));
        CHECK(f.c().deviceLosses == 1);
        REQUIRE(f.ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);
    }
    // A new fence can be queued now, but it is still behind the blocked work.
    motchi_rt_stop_status st{};
    REQUIRE(waitUntil([&] {
        st.struct_size = sizeof st;
        return f.ov->pollStop(&st) == MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    }, 5000));
    CHECK(st.state == MOTCHI_RT_STATE_QUARANTINED);
    CHECK(!f.ov->destroyPermitted());
    CHECK(f.c().removedDeviceRetirements == 0);
    CHECK(f.c().deviceCreates == 1);
    blocker.release();
    CHECK(f.stop() == MOTCHI_RT_OK);
}

// OOM: a job-object commit limit makes the renderer's instance-buffer growth fail for real (WARP allocates
// resource memory in the process). Registered for the WARP lane only.
TEST_CASE("out-of-memory-backoff") {
    if (args().adapter != gfx::AdapterPolicy::Warp) skipBlocked("OOM lane needs WARP (process-committed resources)");
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    REQUIRE(job != nullptr);
    REQUIRE(AssignProcessToJobObject(job, GetCurrentProcess()));
    auto setLimit = [job](SIZE_T bytes) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        if (bytes) {
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
            li.ProcessMemoryLimit = bytes;
        }
        return SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) != FALSE;
    };
    std::atomic<bool> limited{false};
    f.content.onNextBuild([&] {
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof pmc;
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc);
        limited = setLimit(pmc.PrivateUsage + 6 * 1024 * 1024);  // 16 MiB instance buffer cannot be committed
    });
    f.content.setMode(TestContent::Mode::Many, 200000);  // needs a 262144-instance (16 MiB) buffer
    f.ov->invalidate();
    const bool sawOom = waitUntil([&] { return f.c().outOfMemory >= 1 || f.c().deviceLosses >= 1; }, 5000);
    sleepMs(300);
    const OverlayCounters during = f.c();
    REQUIRE(setLimit(0));  // lift the limit
    CHECK(limited.load());
    CHECK(sawOom);
    CHECK(during.outOfMemory >= 1);
    f.content.setMode(TestContent::Mode::Hud);
    const uint64_t p = f.c().presents;
    f.ov->invalidate();
    CHECK(f.waitPresents(p + 1, 15000));  // backoff, then recovery once memory is available again
    CHECK(!f.c().disabled);
    CloseHandle(job);
    std::printf("oom: %llu out-of-memory frames, %llu device losses during the limit\n",
                (unsigned long long)during.outOfMemory, (unsigned long long)during.deviceLosses);
    writeText("q04-oom-" + args().adapterName + ".txt", countersText(during));
}

TEST_CASE("target-destroyed-before-stop") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HWND w = f.ov->window();
    const uint64_t wakeups = f.c().wakeups;
    f.host.destroy();  // host contract breach: no stop before destroying the surface
    const bool disabled = waitUntil([&] { return f.c().disabled; }, 5000);
    CHECK(disabled);
    std::printf("target destroyed: host window alive=%d overlay window alive=%d wakeups +%llu disabled=%d\n",
                IsWindow(f.host.hwnd()) ? 1 : 0, IsWindow(w) ? 1 : 0, (unsigned long long)(f.c().wakeups - wakeups),
                disabled ? 1 : 0);
    CHECK(f.ov->state() == MOTCHI_RT_STATE_FAILED);
    CHECK(f.stop() == MOTCHI_RT_OK);
    CHECK(f.ov->destroyPermitted());
}

// ------------------------------------------------------------------------------------------ stop

TEST_CASE("stop-sequence") {
    Fixture f;
    f.content.setMode(TestContent::Mode::Text);
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HWND w = f.ov->window();
    motchi_rt_stop_status st{};
    st.struct_size = sizeof st;
    CHECK(f.ov->pollStop(&st) == MOTCHI_RT_E_WRONG_STATE);  // not stopping yet
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(f.ov->requestStop(MOTCHI_RT_STOP_SURFACE_CLOSING) == MOTCHI_RT_OK);
    CHECK(f.ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);  // idempotent
    CHECK(f.ov->requestFrame(f.gen) == MOTCHI_RT_E_STOPPING);
    CHECK(f.publish() == MOTCHI_RT_E_STOPPING);
    CHECK(f.ov->start(5) == MOTCHI_RT_E_STOPPING);
    motchi_rt_status r = MOTCHI_RT_PENDING;
    REQUIRE(waitUntil(
        [&] {
            st.struct_size = sizeof st;
            r = f.ov->pollStop(&st);
            return r == MOTCHI_RT_OK;
        },
        10000));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(st.state == MOTCHI_RT_STATE_STOPPED && st.result == MOTCHI_RT_OK && st.struct_size == 24);
    CHECK(f.ov->destroyPermitted());
    CHECK(!IsWindow(w));
    CHECK(f.content.detached());
    CHECK(f.gpu.releasing() == 1);
    st.struct_size = 8;
    CHECK(f.ov->pollStop(&st) == MOTCHI_RT_E_BUFFER_TOO_SMALL);
    // Ordered teardown, compared with the expected sequence (A teardown order and the B 02G real-process trace).
    std::vector<overlay::TraceEvent> ev;
    const std::vector<TraceKind> kinds = teardownKinds(*f.ov, &ev);
    std::vector<std::string> names;
    for (TraceKind k : kinds) names.emplace_back(overlay::toString(k));
    std::vector<std::string> expected;
    {
        std::ifstream in(args().expectDir + "\\teardown-sequence.txt");
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            expected.push_back(line);
        }
    }
    REQUIRE(!expected.empty());
    CHECK(names == expected);
    for (const auto& e : ev) {
        const bool renderSide = e.kind != TraceKind::StopRequested && e.kind != TraceKind::AdmissionClosed &&
                                e.kind != TraceKind::Joined;
        if (renderSide) CHECK(e.threadId == f.ov->renderThreadId());  // released on the owning thread
    }
    for (size_t i = 1; i < ev.size(); ++i) CHECK(ev[i].timeNs >= ev[i - 1].timeNs);
    for (const auto& e : ev)
        if (e.kind == TraceKind::GpuIdleWaitEnd) CHECK(e.detail == static_cast<int32_t>(gfx::WaitResult::Completed));
    const double teardownMs = ev.empty() ? 0 : static_cast<double>(ev.back().timeNs - ev.front().timeNs) / 1e6;
    CHECK(ms < 500.0);  // shutdown budget proposal: p95 <= 500 ms
    std::printf("stop observed quiescent after %.1f ms (trace span %.1f ms)\n", ms, teardownMs);
    {
        std::lock_guard l(f.diag.mutex);
        bool released = false, destroyed = false;
        for (const auto& line : f.diag.lines) {
            released = released || line.find("GPU resources released (teardown; idle wait: completed)") != std::string::npos;
            destroyed = destroyed || line == "overlay window destroyed";
        }
        CHECK(released && destroyed);
    }
    writeText("teardown-trace-" + args().adapterName + ".txt",
              "# S02 overlay teardown trace (" + args().adapterName + "); times relative to the first event\n" +
                  traceText(*f.ov) + countersText(f.c()));
}

TEST_CASE("stop-quarantine") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    HWND w = f.ov->window();
    QueueBlocker blocker;
    REQUIRE(blocker.block(f.gpu.device().Get(), f.gpu.queue().Get()));
    f.ov->invalidate();  // one more frame queued behind the blocked GPU
    sleepMs(100);
    REQUIRE(f.ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);
    motchi_rt_stop_status st{};
    st.struct_size = sizeof st;
    CHECK(f.ov->pollStop(&st) == MOTCHI_RT_PENDING);
    CHECK(st.state == MOTCHI_RT_STATE_STOPPING);
    motchi_rt_status r = MOTCHI_RT_PENDING;
    REQUIRE(waitUntil(
        [&] {
            st.struct_size = sizeof st;
            r = f.ov->pollStop(&st);
            return r != MOTCHI_RT_PENDING;
        },
        8000));
    CHECK(r == MOTCHI_RT_E_QUIESCENCE_TIMEOUT);
    CHECK(st.state == MOTCHI_RT_STATE_QUARANTINED && st.elapsed_ms >= MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS);
    CHECK(f.ov->state() == MOTCHI_RT_STATE_QUARANTINED);
    CHECK(!f.ov->destroyPermitted());
    CHECK(IsWindow(w));  // resources stay alive while the GPU may still use them
    std::vector<TraceKind> kinds = teardownKinds(*f.ov);
    CHECK(std::find(kinds.begin(), kinds.end(), TraceKind::GpuReleaseDeferred) != kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), TraceKind::GpuReleased) == kinds.end());
    CHECK(f.c().quarantineWaits >= 1);
    // The window still answers messages while quarantined (the thread keeps pumping).
    DWORD_PTR result = 0;
    CHECK(SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &result) != 0);
    blocker.release();  // the GPU drains: the quarantined instance completes its stop
    REQUIRE(waitUntil(
        [&] {
            st.struct_size = sizeof st;
            return f.ov->pollStop(&st) == MOTCHI_RT_OK;
        },
        10000));
    CHECK(st.state == MOTCHI_RT_STATE_STOPPED);
    CHECK(f.ov->destroyPermitted());
    CHECK(!IsWindow(w));
    kinds = teardownKinds(*f.ov);
    const auto deferred = std::find(kinds.begin(), kinds.end(), TraceKind::GpuReleaseDeferred);
    const auto releasedAt = std::find(kinds.begin(), kinds.end(), TraceKind::GpuReleased);
    CHECK(deferred != kinds.end() && releasedAt != kinds.end() && deferred < releasedAt);
    writeText("teardown-quarantine-trace-" + args().adapterName + ".txt",
              "# S02 overlay stop with a blocked GPU (" + args().adapterName + ")\n" + traceText(*f.ov) +
                  countersText(f.c()));
}

TEST_CASE("stop-before-ready") {
    requireAdapter();
    HostWindow host;
    TestContent content;
    Readiness ready;
    OverlayOptions o;
    o.target = host.hwnd();
    o.content = &content;
    o.adapter = args().adapter;
    o.readiness = &Readiness::fn;
    o.readinessContext = &ready;
    std::unique_ptr<Overlay> ov;
    REQUIRE(Overlay::create(o, ov) == MOTCHI_RT_OK);
    REQUIRE(ov->start(9) == MOTCHI_RT_PENDING);
    CHECK(ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);
    motchi_rt_stop_status st{};
    REQUIRE(waitUntil(
        [&] {
            st.struct_size = sizeof st;
            return ov->pollStop(&st) == MOTCHI_RT_OK;
        },
        10000));
    CHECK(ready.calls == 1);
    CHECK(ready.status == MOTCHI_RT_OK || ready.status == MOTCHI_RT_E_STOPPING);
    CHECK(ov->destroyPermitted());
}

TEST_CASE("create-validation") {
    TestContent content;
    OverlayOptions o;
    std::unique_ptr<Overlay> ov;
    CHECK(Overlay::create(o, ov) == MOTCHI_RT_E_NULL_ARGUMENT);
    o.content = &content;
    CHECK(Overlay::create(o, ov) == MOTCHI_RT_E_SURFACE_MISMATCH);
    o.target = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1234));
    CHECK(Overlay::create(o, ov) == MOTCHI_RT_E_SURFACE_MISMATCH);
    CHECK(ov == nullptr);
    // A never-started instance stops at once.
    HostWindow host;
    o.target = host.hwnd();
    REQUIRE(Overlay::create(o, ov) == MOTCHI_RT_OK);
    CHECK(ov->state() == MOTCHI_RT_STATE_NEW);
    CHECK(ov->start(0) == MOTCHI_RT_E_INVALID_ARGUMENT);
    CHECK(ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);
    motchi_rt_stop_status st{};
    st.struct_size = sizeof st;
    CHECK(ov->pollStop(&st) == MOTCHI_RT_OK && st.state == MOTCHI_RT_STATE_STOPPED);
    CHECK(ov->destroyPermitted());
}

TEST_CASE("restart-cycles") {
    requireAdapter();
    HostWindow host;
    for (int cycle = 0; cycle < 3; ++cycle) {
        TestContent content;
        Readiness ready;
        OverlayOptions o;
        o.target = host.hwnd();
        o.content = &content;
        o.adapter = args().adapter;
        o.readiness = &Readiness::fn;
        o.readinessContext = &ready;
        std::unique_ptr<Overlay> ov;
        REQUIRE(Overlay::create(o, ov) == MOTCHI_RT_OK);
        REQUIRE(ov->start(static_cast<uint64_t>(cycle + 1)) == MOTCHI_RT_PENDING);
        REQUIRE(waitUntil([&] { return ready.calls == 1; }, 15000));
        CHECK(ready.status == MOTCHI_RT_OK);
        const motchi_rt_surface_info s = host.surface(1, true);
        CHECK(ov->surfaceChanged(&s) == MOTCHI_RT_OK);
        CHECK(waitUntil([&] { return ov->counters().presents >= 1; }, 5000));
        ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN);
        motchi_rt_stop_status st{};
        CHECK(waitUntil(
            [&] {
                st.struct_size = sizeof st;
                return ov->pollStop(&st) == MOTCHI_RT_OK;
            },
            10000));
        CHECK(ov->destroyPermitted());
    }
}

// Informational (escalated assumption): an owned window on another thread attaches the input queues of the
// render thread and the host's window thread. Recorded, not asserted.
TEST_CASE("input-queue-attachment-observation") {
    Fixture f;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    f.host.run([&] { SetFocus(f.host.hwnd()); });
    std::atomic<HWND> seen{reinterpret_cast<HWND>(1)};
    f.content.onNextBuild([&] { seen = GetFocus(); });
    f.ov->invalidate();
    REQUIRE(waitUntil([&] { return seen.load() != reinterpret_cast<HWND>(1); }, 3000));
    HWND hostFocus = nullptr;
    f.host.run([&] { hostFocus = GetFocus(); });
    char line[200];
    std::snprintf(line, sizeof line,
                  "render-thread GetFocus()=%s host focus=%s -> input queues %s\n",
                  seen.load() ? "host window" : "null", hostFocus ? "host window" : "null",
                  seen.load() && seen.load() == hostFocus ? "ATTACHED (shared focus state)" : "not observed as attached");
    std::printf("%s", line);
    writeText("input-queue-attachment-" + args().adapterName + ".txt", line);
}

int main(int argc, char** argv) {
    // Child process spawned by ProbeProcess: create one visible probe window and pump messages. Intercepted
    // before argument parsing and the crash reporter so the helper never touches the overlay or the GPU.
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--foreground-probe") == 0) return foregroundProbeMain();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
