// Q04/Q15 overlay scenarios in a controlled GPU harness: a real host window on its own thread, the real
// overlay (render thread, D3D12, DirectComposition, DirectWrite) on the hardware adapter or WARP, real faults
// (RemoveDevice, GPU queue waits on a test fence, a job-object commit limit) and no hook in product code.
// Independently authored.
#include "motchi/platform/win32.h"
// windows.h first
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../../unit/gfx/alloc_counter.h"
#include "gfx_harness.h"
#include "motchi/overlay/detail/wait_accounting.h"
#include "motchi/overlay/overlay_window.h"
#include "motchi/core/log.h"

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

struct FakeWinEventApi {
    static FakeWinEventApi* active;
    std::atomic<int> registrations{0};
    std::atomic<int> unregistrations{0};
    std::atomic<int> failDestroyRegistrations{1};
    std::atomic<int> failLocationRegistrations{0};
    std::atomic<int> locationAttempts{0};
    std::array<std::atomic<ULONGLONG>, 16> locationAttemptAtMs{};
    std::array<std::atomic<ULONGLONG>, 16> unregistrationAttemptAtMs{};
    std::atomic<int> failUnregisterAttempts{0};
    std::atomic<HWINEVENTHOOK> failUnregister{nullptr};
    std::atomic<WINEVENTPROC> locationCallback{nullptr};
    std::atomic<WINEVENTPROC> destroyCallback{nullptr};
    std::atomic<HWINEVENTHOOK> locationHook{nullptr};
    std::atomic<HWINEVENTHOOK> destroyHook{nullptr};
    HWND moveTargetOnLocationRegister = nullptr;
    LONG moveTargetX = 0, moveTargetY = 0;
    std::atomic<bool> moveOnLocationRegister{false};

    static bool consumeFailure(std::atomic<int>& remaining) {
        int count = remaining.load();
        while (count > 0) {
            if (remaining.compare_exchange_weak(count, count - 1)) return true;
        }
        return false;
    }

    static void recordLocationAttempt(FakeWinEventApi& self) {
        const int index = self.locationAttempts.load(std::memory_order_relaxed);
        if (index < static_cast<int>(self.locationAttemptAtMs.size()))
            self.locationAttemptAtMs[index].store(GetTickCount64(), std::memory_order_relaxed);
        self.locationAttempts.store(index + 1, std::memory_order_release);
    }

    static HWINEVENTHOOK WINAPI registerHook(DWORD eventMin, DWORD, HMODULE, WINEVENTPROC callback, DWORD, DWORD,
                                              DWORD) {
        FakeWinEventApi& self = *active;
        const int registration = self.registrations.fetch_add(1) + 1;
        if (eventMin == EVENT_OBJECT_LOCATIONCHANGE) {
            if (consumeFailure(self.failLocationRegistrations)) {
                recordLocationAttempt(self);
                return nullptr;
            }
        }
        if (eventMin == EVENT_OBJECT_DESTROY && consumeFailure(self.failDestroyRegistrations)) return nullptr;
        if (eventMin == EVENT_OBJECT_LOCATIONCHANGE && self.moveOnLocationRegister.exchange(false)) {
            SetWindowPos(self.moveTargetOnLocationRegister, nullptr, self.moveTargetX, self.moveTargetY, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        const auto token = reinterpret_cast<HWINEVENTHOOK>(static_cast<uintptr_t>(0x100 + registration));
        if (eventMin == EVENT_OBJECT_LOCATIONCHANGE) {
            self.locationCallback.store(callback);
            self.locationHook.store(token);
        } else {
            self.destroyCallback.store(callback);
            self.destroyHook.store(token);
        }
        if (eventMin == EVENT_OBJECT_LOCATIONCHANGE) recordLocationAttempt(self);
        return token;
    }

    static BOOL WINAPI unregisterHook(HWINEVENTHOOK hook) {
        FakeWinEventApi& self = *active;
        const int index = self.unregistrations.load(std::memory_order_relaxed);
        const bool failed = hook == self.failUnregister.load() && consumeFailure(self.failUnregisterAttempts);
        if (index < static_cast<int>(self.unregistrationAttemptAtMs.size()))
            self.unregistrationAttemptAtMs[index].store(GetTickCount64(), std::memory_order_relaxed);
        self.unregistrations.store(index + 1, std::memory_order_release);
        return failed ? FALSE : TRUE;
    }
};

FakeWinEventApi* FakeWinEventApi::active = nullptr;

struct ActiveFakeWinEventApi {
    explicit ActiveFakeWinEventApi(FakeWinEventApi& api) { FakeWinEventApi::active = &api; }
    ~ActiveFakeWinEventApi() { FakeWinEventApi::active = nullptr; }
};

std::string countersText(const OverlayCounters& k);

// Foreground probes run outside the overlay target's PID so target-process WinEvent hooks cannot contaminate
// the idle-wakeup assertion. They are visible before sampling, so the measured transition has no show/location
// side effects.
constexpr wchar_t kProbeClass[] = L"MotchiS02ForegroundProbe";
constexpr UINT kSwitchProbe = WM_APP + 1;

LRESULT CALLBACK foregroundProbeProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message != kSwitchProbe) return DefWindowProcW(window, message, wParam, lParam);
    const HWND next = reinterpret_cast<HWND>(lParam);
    DWORD pid = 0;
    wchar_t className[std::size(kProbeClass)]{};
    if (GetForegroundWindow() != window || !GetWindowThreadProcessId(next, &pid) || pid != wParam ||
        pid == GetCurrentProcessId() || !GetClassNameW(next, className, static_cast<int>(std::size(className))) ||
        std::wstring_view(className) != kProbeClass) return FALSE;
    return SetForegroundWindow(next);
}

int foregroundProbeMain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = foregroundProbeProcedure;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kProbeClass;
    RegisterClassExW(&wc);
    HWND h = CreateWindowExW(0, kProbeClass, L"Motchi foreground probe", WS_OVERLAPPEDWINDOW, 40, 40, 220, 160,
                             nullptr, nullptr, wc.hInstance, nullptr);
    if (!h) return 2;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

HWND childVisibleWindow(DWORD pid) {
    struct Context { DWORD pid; HWND window; } context{pid, nullptr};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto* ctx = reinterpret_cast<Context*>(data);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == ctx->pid && IsWindowVisible(window)) {
            ctx->window = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));
    return context.window;
}

struct ProbeProcess {
    PROCESS_INFORMATION process{};
    HWND window = nullptr;

    ProbeProcess() {
        wchar_t executable[MAX_PATH]{};
        if (!GetModuleFileNameW(nullptr, executable, MAX_PATH)) return;
        std::wstring command = L"\"" + std::wstring(executable) + L"\" --foreground-probe";
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
            return;
        (void)waitUntil([&] {
            window = childVisibleWindow(process.dwProcessId);
            return window != nullptr;
        }, 5000);
    }
    ~ProbeProcess() {
        if (!process.hProcess) return;
        PostThreadMessageW(process.dwThreadId, WM_QUIT, 0, 0);
        if (WaitForSingleObject(process.hProcess, 2000) != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 0);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    ProbeProcess(const ProbeProcess&) = delete;
    ProbeProcess& operator=(const ProbeProcess&) = delete;
    bool ok() const { return window != nullptr; }
};

bool observeForeground(HWND window) {
    SetForegroundWindow(window);
    return waitUntil([&] { return GetForegroundWindow() == window; }, 2000);
}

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
                  "wakeups=%llu selfWakeups=%llu messageWakeups=%llu schedulerWakeups=%llu renders=%llu presents=%llu frameRequests=%llu coalescedRequests=%llu staleRequests=%llu\n"
                  "surfaceGenerations=%llu busySkips=%llu gpuStallWarnings=%llu surfaceCreates=%llu surfaceResizes=%llu\n"
                  "surfaceReleases=%llu surfaceRecreations=%llu deviceCreates=%llu deviceLosses=%llu\n"
                  "deviceRecoveryAttempts=%llu deviceRecoveryFailures=%llu outOfMemory=%llu renderErrors=%llu\n"
                  "providerErrors=%llu providerPasses=%llu staleEntriesSkipped=%llu sinkDrops=%llu hides=%llu\n"
                  "closeRequestsIgnored=%llu showsSuppressed=%llu gpuBlockingWaits=%llu gpuWaitTimeouts=%llu\n"
                  "quarantineWaits=%llu lastDrawCalls=%u lastInstances=%u state=%u disabled=%d adapterSoftware=%d\n"
                  "adapterDrivesTargetMonitor=%d surfaceCapacity=%ux%u removedDeviceRetirements=%llu\n",
                  (unsigned long long)k.wakeups, (unsigned long long)k.selfWakeups,
                  (unsigned long long)k.messageWakeups, (unsigned long long)k.schedulerWakeups,
                  (unsigned long long)k.renders, (unsigned long long)k.presents,
                  (unsigned long long)k.frameRequests, (unsigned long long)k.coalescedRequests,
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

TEST_CASE("window-event-lifecycle") {
    HostWindow host;
    FakeWinEventApi fake;
    FakeWinEventApi::active = &fake;
    const overlay::detail::WinEventApi api{&FakeWinEventApi::registerHook, &FakeWinEventApi::unregisterHook};
    log::Log sink;
    overlay::OverlayWindow window(&api);
    REQUIRE(window.create(host.hwnd(), &sink));
    CHECK(window.takeTargetChanged());  // create() marks the initial placement dirty

    // The first registration is intentionally partial. Its installed sibling must not route callbacks, and
    // the next tracking request retries only the missing event slot.
    CHECK(!window.setTracking(true));
    CHECK(window.tracking());
    CHECK(window.takeTargetChanged());  // registration status itself schedules a placement refresh
    REQUIRE(fake.locationCallback.load() != nullptr);
    fake.locationCallback.load()(fake.locationHook.load(), EVENT_OBJECT_LOCATIONCHANGE, host.hwnd(), OBJID_WINDOW, 0,
                                 0, 0);
    CHECK(!window.takeTargetChanged());
    CHECK(window.setTracking(true));
    CHECK(fake.registrations.load() == 3);
    fake.locationCallback.load()(fake.locationHook.load(), EVENT_OBJECT_LOCATIONCHANGE, host.hwnd(), OBJID_WINDOW, 0,
                                 0, 0);
    CHECK(window.takeTargetChanged());

    // A failed unhook is returned to the caller and logged. Its handle is retained, but callbacks are inert
    // after the thread-local route is cleared; a later stop retry can remove the retained handle.
    CHECK(!window.takeTargetChanged());
    fake.failUnregister.store(fake.locationHook.load());
    fake.failUnregisterAttempts.store(1);
    CHECK(!window.setTracking(false));
    CHECK(window.tracking());
    fake.locationCallback.load()(fake.locationHook.load(), EVENT_OBJECT_LOCATIONCHANGE, host.hwnd(), OBJID_WINDOW, 0,
                                 0, 0);
    CHECK(!window.takeTargetChanged());
    fake.failUnregister.store(nullptr);
    CHECK(window.setTracking(false));
    CHECK(!window.tracking());
    fake.locationCallback.load()(fake.locationHook.load(), EVENT_OBJECT_LOCATIONCHANGE, host.hwnd(), OBJID_WINDOW, 0,
                                 0, 0);
    CHECK(!window.takeTargetChanged());
    CHECK(fake.unregistrations.load() == 3);

    log::Record records[log::Log::kRingSize]{};
    const size_t count = sink.recent(records, std::size(records));
    bool registrationLogged = false, deregistrationLogged = false;
    for (size_t i = 0; i < count; ++i) {
        const std::string_view message = records[i].contextView();
        registrationLogged |= message.find("WinEvent registration incomplete") != std::string_view::npos;
        deregistrationLogged |= message.find("WinEvent deregistration failed") != std::string_view::npos;
    }
    CHECK(registrationLogged);
    CHECK(deregistrationLogged);
    FakeWinEventApi::active = nullptr;
}

TEST_CASE("window-event-recovery-refreshes-placement") {
    FakeWinEventApi fake;
    ActiveFakeWinEventApi active(fake);
    const overlay::detail::WinEventApi api{&FakeWinEventApi::registerHook, &FakeWinEventApi::unregisterHook};
    Fixture f;
    f.options.winEventApiForTests = api;
    f.content.setMode(TestContent::Mode::FullViewport);
    fake.failDestroyRegistrations.store(0);
    fake.failLocationRegistrations.store(1);
    fake.moveTargetOnLocationRegister = f.host.hwnd();
    fake.moveTargetX = 180;
    fake.moveTargetY = 130;
    fake.moveOnLocationRegister.store(true);

    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    REQUIRE(waitUntil([&] { return fake.registrations.load() >= 3; }, 5000));

    CHECK(waitUntil([&] {
        const RECT client = f.host.clientScreenRect(), overlayRect = windowRect(f.ov->window());
        return EqualRect(&client, &overlayRect) != FALSE;
    }, 3000));
    CHECK(fake.registrations.load() == 3);  // partial attempt then one missing-slot retry
    CHECK(f.stop() == MOTCHI_RT_OK);
}

TEST_CASE("window-event-retry-deadline-survives-render-wakes") {
    FakeWinEventApi fake;
    ActiveFakeWinEventApi active(fake);
    const overlay::detail::WinEventApi api{&FakeWinEventApi::registerHook, &FakeWinEventApi::unregisterHook};
    std::atomic<unsigned> injectedWakeRequests{0};
    Fixture f;
    f.options.winEventApiForTests = api;
    f.content.setMode(TestContent::Mode::FullViewport);
    f.content.onNextBuild([&] {
        f.ov->invalidate();  // remains queued until the deliberately slow render tick finishes
        injectedWakeRequests.fetch_add(1);
        Sleep(350);  // exceeds the retry interval before the first failed hook call
    });
    fake.failDestroyRegistrations.store(0);
    fake.failLocationRegistrations.store(8);

    REQUIRE(f.start());
    const uint64_t wakeupsBeforePublish = f.c().wakeups;
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    REQUIRE(waitUntil([&] { return fake.registrations.load() >= 2; }, 5000));
    REQUIRE(waitUntil([&] { return fake.locationAttempts.load(std::memory_order_acquire) >= 1; }, 1000));
    const uint64_t wakeupsAfterFirstFailure = f.c().wakeups;
    const ULONGLONG firstAttemptAt = fake.locationAttemptAtMs[0].load();
    const ULONGLONG retryDeadline = GetTickCount64() + 2000;
    while (fake.locationAttempts.load() < 2 && GetTickCount64() < retryDeadline) {
        f.ov->invalidate();
        Sleep(10);
    }
    REQUIRE(fake.locationAttempts.load() >= 2);
    const ULONGLONG retryAttemptAt = fake.locationAttemptAtMs[1].load();
    REQUIRE(firstAttemptAt > 0);
    REQUIRE(retryAttemptAt > 0);
    REQUIRE(retryAttemptAt >= firstAttemptAt);  // validate ordering before unsigned subtraction
    CHECK(retryAttemptAt - firstAttemptAt >= 250);  // deadline starts after the failed API attempt, even on a slow tick
    CHECK(injectedWakeRequests.load() > 0);
    CHECK(f.c().wakeups > wakeupsAfterFirstFailure);
    CHECK(f.c().wakeups >= wakeupsBeforePublish + 2);  // observe the queued wake after the slow tick
    CHECK(f.stop() == MOTCHI_RT_OK);
}

TEST_CASE("window-event-disable-unhook-honors-retry-deadline") {
    FakeWinEventApi fake;
    ActiveFakeWinEventApi active(fake);
    const overlay::detail::WinEventApi api{&FakeWinEventApi::registerHook, &FakeWinEventApi::unregisterHook};
    std::atomic<bool> destroyInjected{false};
    Fixture f;
    f.options.winEventApiForTests = api;
    f.content.setMode(TestContent::Mode::FullViewport);
    fake.failDestroyRegistrations.store(0);

    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    REQUIRE(waitUntil([&] { return fake.registrations.load() == 2; }, 5000));
    REQUIRE(fake.destroyCallback.load() != nullptr);
    fake.failUnregister.store(fake.locationHook.load());
    fake.failUnregisterAttempts.store(1);

    f.content.onNextBuild([&] {
        const auto callback = fake.destroyCallback.load();
        if (callback) callback(fake.destroyHook.load(), EVENT_OBJECT_DESTROY, f.host.hwnd(), OBJID_WINDOW, 0, 0, 0);
        destroyInjected.store(callback != nullptr);
        f.ov->invalidate();
    });
    f.ov->invalidate();
    REQUIRE(waitUntil([&] { return destroyInjected.load(); }, 5000));
    REQUIRE(waitUntil([&] { return fake.unregistrations.load(std::memory_order_acquire) >= 2; }, 5000));
    const uint64_t wakeupsAfterDisable = f.c().wakeups;
    const ULONGLONG failedUnhookAt = fake.unregistrationAttemptAtMs[0].load();
    const ULONGLONG retryDeadline = GetTickCount64() + 2000;
    while (fake.unregistrations.load(std::memory_order_acquire) < 3 && GetTickCount64() < retryDeadline) {
        f.ov->invalidate();
        Sleep(10);
    }
    REQUIRE(fake.unregistrations.load() >= 3);
    const ULONGLONG retryUnhookAt = fake.unregistrationAttemptAtMs[2].load();
    REQUIRE(failedUnhookAt > 0);
    REQUIRE(retryUnhookAt > 0);
    REQUIRE(retryUnhookAt >= failedUnhookAt);
    CHECK(retryUnhookAt - failedUnhookAt >= 250);  // failed disable-time unhook is not retried in the same tick
    CHECK(f.c().wakeups > wakeupsAfterDisable);
    CHECK(f.stop() == MOTCHI_RT_OK);
}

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
    struct BuildGate {
        std::mutex mutex;
        std::condition_variable changed;
        bool parked = false;
        bool released = false;

        void park() {
            std::unique_lock lock(mutex);
            parked = true;
            changed.notify_all();
            changed.wait(lock, [&] { return released; });
        }
        bool waitUntilParked(std::chrono::milliseconds timeout) {
            std::unique_lock lock(mutex);
            return changed.wait_for(lock, timeout, [&] { return parked; });
        }
        void release() {
            {
                std::lock_guard lock(mutex);
                released = true;
            }
            changed.notify_all();
        }
    };
    struct ReleaseOnExit {
        std::shared_ptr<BuildGate> gate;
        ~ReleaseOnExit() { gate->release(); }
    };

    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(300);  // settle
    const OverlayCounters beforeBurst = f.c();
    const uint64_t presentsBeforeBurst = beforeBurst.presents;
    f.content.setMode(TestContent::Mode::Empty);
    auto gate = std::make_shared<BuildGate>();
    ReleaseOnExit releaseOnExit{gate};
    f.content.onNextBuild([gate] { gate->park(); });
    f.ov->invalidate();  // pause after the current build has drained its mailbox slot
    REQUIRE(gate->waitUntilParked(std::chrono::seconds(5)));
    f.content.setMode(TestContent::Mode::Hud);  // the parked build already captured Empty

    const OverlayCounters a = f.c();  // includes the request that entered the parked build
    for (int i = 0; i < 1000; ++i) CHECK(f.ov->requestFrame(f.gen) == MOTCHI_RT_OK);
    const OverlayCounters burst = f.c();
    CHECK(burst.frameRequests - a.frameRequests == 1000);
    CHECK(burst.coalescedRequests - a.coalescedRequests == 999);

    gate->release();
    REQUIRE(f.waitPresents(presentsBeforeBurst + 1, 5000));  // only the queued burst can present Hud content
    sleepMs(300);
    const OverlayCounters b = f.c();
    CHECK(b.presents - presentsBeforeBurst == 1);
    CHECK(f.ov->requestFrame(f.gen - 1) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(f.ov->requestFrame(0) == MOTCHI_RT_E_STALE_GENERATION);
    CHECK(f.c().staleRequests == b.staleRequests + 2);
    // Settled: a full second with no request renders, presents and wakes nothing.
    const OverlayCounters s0 = f.c();
    sleepMs(1000);
    const OverlayCounters s1 = f.c();
    CHECK(s1.renders == s0.renders);
    CHECK(s1.presents == s0.presents);
    CHECK(s1.wakeups == s0.wakeups);
    char line[256];
    std::snprintf(line, sizeof line,
                  "settled 1000 ms: renders %llu presents %llu wakeups %llu; burst of 1000 requests -> %llu presents, %llu coalesced\n",
                  (unsigned long long)(s1.renders - s0.renders), (unsigned long long)(s1.presents - s0.presents),
                  (unsigned long long)(s1.wakeups - s0.wakeups), (unsigned long long)(b.presents - presentsBeforeBurst),
                  (unsigned long long)(burst.coalescedRequests - a.coalescedRequests));
    std::printf("%s", line);
    writeText("q15-idle-" + args().adapterName + ".txt", std::string(line) + countersText(s1));
}

TEST_CASE("wait-accounting") {
    using namespace overlay::detail;
    OverlayCounters counts{};
    const auto check = [&](DWORD result, DWORD handles, uint64_t total, uint64_t self, uint64_t messages,
                           uint64_t scheduled) {
        accountWait(counts, result, handles);
        CHECK(counts.wakeups == total);
        CHECK(counts.selfWakeups == self);
        CHECK(counts.messageWakeups == messages);
        CHECK(counts.schedulerWakeups == scheduled);
    };
    check(WAIT_OBJECT_0 + FirstDevice, FirstDevice, 1, 0, 1, 0);  // message queue, no DXGI handles
    check(WAIT_OBJECT_0 + FirstDevice, FirstDevice + 2, 2, 1, 1, 0);  // DXGI removal
    check(WAIT_OBJECT_0 + FirstDevice + 1, FirstDevice + 2, 3, 2, 1, 0);  // DXGI budget
    check(WAIT_OBJECT_0 + FirstDevice + 2, FirstDevice + 2, 4, 2, 2, 0);  // queue with both DXGI handles
    check(WAIT_OBJECT_0 + Request, FirstDevice, 5, 3, 2, 1);
    check(WAIT_OBJECT_0 + Timer, FirstDevice, 6, 4, 2, 2);
    check(WAIT_OBJECT_0 + Stop, FirstDevice, 7, 5, 2, 2);
    check(WAIT_FAILED, FirstDevice, 8, 5, 2, 2);
}

TEST_CASE("idle-ignores-unrelated-foreground") {
    Fixture f;
    f.options.frameRateLimit = 60;
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    sleepMs(300);

    ProbeProcess first;
    ProbeProcess second;
    REQUIRE(first.ok() && second.ok());
    if (!observeForeground(first.window)) skipBlocked("foreground activation unavailable");
    sleepMs(300);  // settle the first probe's activation before measuring
    const OverlayCounters before = f.c();
    REQUIRE(GetForegroundWindow() == first.window);

    DWORD_PTR accepted = 0;
    const LRESULT switched = SendMessageTimeoutW(first.window, kSwitchProbe, second.process.dwProcessId,
                                                  reinterpret_cast<LPARAM>(second.window),
                                                  SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &accepted);
    if (!switched || !accepted || !waitUntil([&] { return GetForegroundWindow() == second.window; }, 2000))
        skipBlocked("foreground activation between unrelated windows unavailable");
    sleepMs(400);  // allow queued event delivery to settle before the final aggregate sample
    const OverlayCounters after = f.c();
    CHECK(GetForegroundWindow() == second.window);
    CHECK(after.renders == before.renders);
    CHECK(after.presents == before.presents);
    CHECK(after.wakeups == before.wakeups);
    CHECK(after.selfWakeups == before.selfWakeups);
    CHECK(after.messageWakeups == before.messageWakeups);
    CHECK(after.schedulerWakeups == before.schedulerWakeups);
    std::printf("unrelated foreground A -> B over 400 ms: wakeups=%llu renders=%llu presents=%llu\n",
                (unsigned long long)(after.wakeups - before.wakeups),
                (unsigned long long)(after.renders - before.renders),
                (unsigned long long)(after.presents - before.presents));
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
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--foreground-probe") == 0) return foregroundProbeMain();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
