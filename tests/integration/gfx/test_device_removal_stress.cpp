// Repeated D3D12 device-removal stress for the S02 overlay (residual risk R-S02-1: a removed device cannot confirm
// GPU completion, so its objects are freed after the removed-device grace period). Each cycle creates a fresh
// Overlay on the same approved host window, renders, and injects a real ID3D12Device5::RemoveDevice at one of four
// points: idle, frames in flight behind a blocked queue, during a surface change, and during stop. The three
// recovery points verify a replacement device and a repainted frame; the stop point verifies a clean, bounded stop.
// Every cycle ends with a clean stop. After the run, thread growth must stay within the documented steady budget,
// top-level windows must return to baseline, and handles/private memory must stay within the bounds below. Every wait is bounded and a
// watchdog fails the process instead of letting it hang. Test-only, independently authored.
//
// Command line (defaults are the registered CTest configuration):
//   --cycles N        measured cycles after the warm-up (default 100; the warm-up adds 4)
//   --retire-ms M     removedDeviceRetireMs of the stress instances (default 150, see stressConfig)
//   --watchdog-ms T   whole-process deadline before the test fails itself (default 100000)
#include "motchi/platform/win32.h"
// windows.h first
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "gfx_harness.h"

using namespace motchi;
using namespace motchi::gfxtest;
using overlay::Overlay;
using overlay::OverlayCounters;
using overlay::OverlayOptions;
using overlay::TraceKind;

namespace {

// The repository's steady-process budget allows at most 75 extra handles and 4 extra threads after startup, and flags
// sustained private growth above 8 MiB/hour (docs/quality/PERFORMANCE_BUDGETS.md). Two 104-cycle WARP runs observed
// +1 handle, +4.17/+7.15 MiB private, and 0/+1 threads; the +8 handles/+8 MiB test bounds reflect those results.
constexpr long long kMaxHandleGrowth = 8;
constexpr long long kMaxPrivateGrowthBytes = 8LL * 1024 * 1024;
constexpr long long kMaxThreadGrowth = 4;

constexpr int kPoints = 4;
constexpr int kWarmupCycles = kPoints;  // one cycle at every removal point, excluded from the baseline
constexpr int kBaseW = 960, kBaseH = 540;
constexpr int kAltW = 800, kAltH = 450;

struct StressConfig {
    int cycles = 100;
    // Default is 1000 ms (product). The stress uses 150 ms because recreation waits for the grace period: at
    // 1000 ms each recovery costs over a second, and 100 cycles would not fit the registered 120 s timeout.
    // The product default is exercised by the existing bounded-device-recovery case and by `--retire-ms 1000`.
    uint32_t retireMs = 150;
    int watchdogMs = 100000;
    // Default: the queued frame's GPU work drains right after the removal (as in bounded-device-recovery). With
    // --hold-queue the work stays blocked until the replacement device is verified: a reproduction of a removal
    // while the old queue never drains (see the report of this session).
    bool holdQueueAfterRemoval = false;
};

// Unlike the shared GPU harness helper, this scenario drops its test-owned fence reference as soon as the queued
// work is signaled. Device recreation must not be delayed by a stale stress-fixture reference.
class StressQueueBlocker {
public:
    bool block(ID3D12Device* device, ID3D12CommandQueue* queue) {
        if (!device || !queue) return false;
        if (!fence_ && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
        ++value_;
        return SUCCEEDED(queue->Wait(fence_.Get(), value_));
    }
    void release() {
        if (fence_ && SUCCEEDED(fence_->Signal(value_))) fence_.Reset();
    }
    ~StressQueueBlocker() { release(); }

private:
    ComPtr<ID3D12Fence> fence_;
    uint64_t value_ = 0;
};

StressConfig& stressConfig() {
    static StressConfig c;
    return c;
}
void parseStressArgs(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--hold-queue") == 0) {
            stressConfig().holdQueueAfterRemoval = true;
            continue;
        }
        if (i + 1 >= argc) break;
        if (std::strcmp(argv[i], "--cycles") == 0) stressConfig().cycles = std::atoi(argv[i + 1]);
        else if (std::strcmp(argv[i], "--retire-ms") == 0) stressConfig().retireMs = static_cast<uint32_t>(std::atoi(argv[i + 1]));
        else if (std::strcmp(argv[i], "--watchdog-ms") == 0) stressConfig().watchdogMs = std::atoi(argv[i + 1]);
    }
}

// ------------------------------------------------------------------------------------------ process sampling

struct ProcSample {
    DWORD handles = 0;
    SIZE_T privateBytes = 0;
    DWORD threads = 0;
    int windows = 0;  // top-level windows of this process, visible or not
};

struct ProcessSamplingApi {
    decltype(&GetProcessHandleCount) getHandleCount = &GetProcessHandleCount;
    decltype(&K32GetProcessMemoryInfo) getMemoryInfo = &K32GetProcessMemoryInfo;
    decltype(&CreateToolhelp32Snapshot) createSnapshot = &CreateToolhelp32Snapshot;
    decltype(&Thread32First) threadFirst = &Thread32First;
    decltype(&Thread32Next) threadNext = &Thread32Next;
    decltype(&CloseHandle) closeHandle = &CloseHandle;
    decltype(&EnumWindows) enumWindows = &EnumWindows;
    decltype(&GetWindowThreadProcessId) windowProcessId = &GetWindowThreadProcessId;
};

bool countProcessThreads(DWORD& count, const ProcessSamplingApi& api) {
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = api.createSnapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    if (!api.threadFirst(snap, &te)) {
        (void)api.closeHandle(snap);
        return false;
    }
    do {
        if (te.th32OwnerProcessID == pid) ++count;
        te.dwSize = sizeof te;
        SetLastError(ERROR_SUCCESS);
    } while (api.threadNext(snap, &te));
    const bool endedNormally = GetLastError() == ERROR_NO_MORE_FILES;
    const bool closed = api.closeHandle(snap) != FALSE;
    return endedNormally && closed;
}

bool countProcessWindows(int& count, const ProcessSamplingApi& api) {
    struct Ctx {
        DWORD pid;
        int* count;
        const ProcessSamplingApi* api;
        bool failed;
    } ctx{GetCurrentProcessId(), &count, &api, false};
    const BOOL enumerated = api.enumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            if (c->api->windowProcessId(h, &pid) == 0) {
                c->failed = true;
                return FALSE;
            }
            if (pid == c->pid) ++*c->count;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return enumerated != FALSE && !ctx.failed;
}

bool sampleProcess(ProcSample& s, const ProcessSamplingApi& api = {}) {
    s = {};
    if (!api.getHandleCount(GetCurrentProcess(), &s.handles)) return false;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof pmc;
    if (!api.getMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc))
        return false;
    s.privateBytes = pmc.PrivateUsage;
    return countProcessThreads(s.threads, api) && countProcessWindows(s.windows, api);
}

// ------------------------------------------------------------------------------------------ one cycle

enum class StressPoint : int { Idle = 0, InFlight = 1, SurfaceChange = 2, DuringStop = 3 };

const char* pointName(StressPoint p) {
    switch (p) {
        case StressPoint::Idle: return "idle";
        case StressPoint::InFlight: return "in-flight";
        case StressPoint::SurfaceChange: return "surface-change";
        case StressPoint::DuringStop: return "during-stop";
    }
    return "?";
}
// Run surface-change and during-stop barriers before the known-sensitive in-flight point, so one recovery defect
// cannot prevent the other lifecycle scenarios from being exercised in the bounded warm-up.
StressPoint pointFor(int cycle) {
    switch (cycle % kPoints) {
        case 0: return StressPoint::Idle;
        case 1: return StressPoint::SurfaceChange;
        case 2: return StressPoint::DuringStop;
        default: return StressPoint::InFlight;
    }
}

// One overlay instance on the shared host window (the host outlives the cycles, as the standalone host's window would).
struct CycleFixture {
    explicit CycleFixture(HostWindow& h) : host(h) {}
    HostWindow& host;
    TestContent content;
    TestGpuObserver gpu;
    Readiness ready;
    DiagnosticCapture diag;
    OverlayOptions options;
    std::unique_ptr<Overlay> ov;
    uint64_t gen = 0;
    const int failuresAtStart = failures();

    // On a failed cycle: the lifecycle trace and key counters go to stderr (triage evidence, as the neighbouring fixture).
    void dumpOnFailure() const {
        if (!ov) return;
        const OverlayCounters k = ov->counters();
        std::fprintf(stderr, "--- cycle overlay trace ---\n%s", traceText(*ov).c_str());
        std::fprintf(stderr,
                     "state=%u disabled=%d deviceCreates=%llu deviceLosses=%llu recoveryAttempts=%llu renders=%llu "
                     "presents=%llu gpuBlockingWaits=%llu gpuWaitTimeouts=%llu quarantineWaits=%llu removedRetired=%llu "
                     "recoveryFailures=%llu\n",
                     k.state, k.disabled ? 1 : 0, (unsigned long long)k.deviceCreates, (unsigned long long)k.deviceLosses,
                     (unsigned long long)k.deviceRecoveryAttempts, (unsigned long long)k.renders,
                     (unsigned long long)k.presents, (unsigned long long)k.gpuBlockingWaits,
                     (unsigned long long)k.gpuWaitTimeouts, (unsigned long long)k.quarantineWaits,
                     (unsigned long long)k.removedDeviceRetirements, (unsigned long long)k.deviceRecoveryFailures);
        std::fprintf(stderr, "gpu created=%d releasing=%d\n", gpu.created(), gpu.releasing());
    }

    bool start() {
        options.target = host.hwnd();
        options.content = &content;
        options.adapter = args().adapter;
        options.readiness = &Readiness::fn;
        options.readinessContext = &ready;
        options.diagnostic = &DiagnosticCapture::fn;
        options.diagnosticContext = &diag;
        options.gpuObserver = &gpu;
        options.removedDeviceRetireMs = stressConfig().retireMs;
        if (Overlay::create(options, ov) != MOTCHI_RT_OK) return false;
        if (ov->start(1) != MOTCHI_RT_PENDING) return false;
        return waitUntil([&] { return ready.calls.load() == 1; }, 15000) && ready.status.load() == MOTCHI_RT_OK;
    }
    motchi_rt_status publish() {
        const motchi_rt_surface_info s = host.surface(++gen, true);
        return ov->surfaceChanged(&s);
    }
    OverlayCounters c() const { return ov->counters(); }
    bool waitPresents(uint64_t atLeast, int ms = 5000) {
        return waitUntil([&] { return c().presents >= atLeast; }, ms);
    }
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
    ~CycleFixture() {
        if (failures() != failuresAtStart) dumpOnFailure();
        if (ov && !ov->destroyPermitted()) stop();
    }
};

bool traceContains(const Overlay& overlay, TraceKind kind) {
    overlay::TraceEvent events[Overlay::kTraceCapacity];
    const size_t count = overlay.trace(events, Overlay::kTraceCapacity);
    return std::any_of(events, events + count, [kind](const overlay::TraceEvent& event) { return event.kind == kind; });
}

// Waits (bounded) for the removed device to be replaced and for a frame to be presented on the replacement.
void verifyRecovery(CycleFixture& f) {
    REQUIRE(waitUntil([&] { return f.c().deviceLosses == 1; }, 5000));
    REQUIRE(waitUntil([&] { return f.c().deviceCreates == 2; }, 10000));
    const uint64_t p = f.c().presents;
    f.ov->invalidate();
    REQUIRE(f.waitPresents(p + 1, 10000));
    CHECK(!f.c().disabled);
    CHECK(f.ov->state() == MOTCHI_RT_STATE_READY);
    CHECK(f.c().removedDeviceRetirements == 1);
    CHECK(f.gpu.created() == 2 && f.gpu.releasing() == 1);
}

struct RunStats {
    int cyclesRun = 0;
    int perPoint[kPoints] = {};
    double maxCycleMs = 0;
};

// One cycle. Throws RequireFailed (after counting the failure) when a REQUIRE does not hold.
void runCycle(HostWindow& host, StressPoint point) {
    host.resizeClient(kBaseW, kBaseH);  // every cycle starts from the same surface
    CycleFixture f(host);
    f.content.setMode(point == StressPoint::SurfaceChange ? TestContent::Mode::FullViewport : TestContent::Mode::Text);
    REQUIRE(f.start());
    REQUIRE(f.publish() == MOTCHI_RT_OK);
    REQUIRE(f.waitPresents(1));
    const HWND window = f.ov->window();
    const bool recovers = point != StressPoint::DuringStop;
    switch (point) {
        case StressPoint::Idle: {
            sleepMs(50);  // the overlay sleeps; the removal is observed without any frame
            REQUIRE(f.gpu.removeDevice());
            verifyRecovery(f);
            break;
        }
        case StressPoint::InFlight: {
            // A frame is submitted behind a queue wait the test controls; the device is removed with it in flight.
            struct Stalled {
                StressQueueBlocker blocker;
                std::atomic<uint64_t> presentsAtSubmit{0};
            };
            auto stall = std::make_shared<Stalled>();
            f.content.onNextBuild([&f, stall] {
                if (stall->blocker.block(f.gpu.device().Get(), f.gpu.queue().Get()))
                    stall->presentsAtSubmit = f.c().presents;
            });
            f.ov->invalidate();
            REQUIRE(waitUntil(
                [&] {
                    const uint64_t p = stall->presentsAtSubmit.load();
                    return p != 0 && f.c().presents > p;
                },
                5000));
            REQUIRE(f.gpu.removeDevice());
            const bool hold = stressConfig().holdQueueAfterRemoval;
            if (!hold) stall->blocker.release();  // the removed queue's work drains right after the removal
            verifyRecovery(f);
            if (hold) stall->blocker.release();  // only now: the replacement was verified with the old queue blocked
            break;
        }
        case StressPoint::SurfaceChange: {
            const uint64_t oldSurfaceChanges = f.content.surfaceChanges();
            const uint64_t oldPresents = f.c().presents;
            host.resizeClient(kAltW, kAltH);
            REQUIRE(f.publish() == MOTCHI_RT_OK);  // new surface generation while the device is alive
            REQUIRE(waitUntil([&] {
                return f.content.surfaceChanges() > oldSurfaceChanges && f.content.lastSurface().generation == f.gen &&
                       f.c().presents > oldPresents;
            }, 5000));  // observe the new surface presented before injecting device removal
            struct RemovalResult {
                std::atomic<bool> complete{false};
                std::atomic<bool> removed{false};
            };
            auto removal = std::make_shared<RemovalResult>();
            f.content.onNextBuild([&f, removal] {
                removal->removed = f.gpu.removeDevice();
                removal->complete = true;
            });
            f.ov->invalidate();
            REQUIRE(waitUntil([&] { return removal->complete.load(); }, 5000));
            REQUIRE(removal->removed.load());
            verifyRecovery(f);
            break;
        }
        case StressPoint::DuringStop: {
            // Observe an actual submitted frame behind the blocked queue, then observe stop enter its GPU idle wait.
            struct StopQueueState {
                StressQueueBlocker blocker;
                std::atomic<uint64_t> presentsAtSubmit{0};
                std::atomic<bool> queued{false};
            };
            auto queueState = std::make_shared<StopQueueState>();
            ComPtr<ID3D12Device5> deviceToRemove;
            {
                ComPtr<ID3D12Device> device = f.gpu.device();
                REQUIRE(device && SUCCEEDED(device.As(&deviceToRemove)));
            }
            f.content.onNextBuild([&f, queueState] {
                if (queueState->blocker.block(f.gpu.device().Get(), f.gpu.queue().Get())) {
                    queueState->presentsAtSubmit = f.c().presents;
                    queueState->queued = true;
                }
            });
            f.ov->invalidate();
            REQUIRE(waitUntil([&] {
                const uint64_t before = queueState->presentsAtSubmit.load();
                return queueState->queued.load() && f.c().presents > before;
            }, 5000));
            REQUIRE(f.ov->requestStop(MOTCHI_RT_STOP_HOST_SHUTDOWN) == MOTCHI_RT_OK);
            REQUIRE(waitUntil([&] { return traceContains(*f.ov, TraceKind::GpuIdleWaitBegin); }, 10000));
            deviceToRemove->RemoveDevice();  // retain only the test reference after observer release at stop entry
            REQUIRE(waitUntil([&] { return deviceToRemove->GetDeviceRemovedReason() != S_OK; }, 5000));
            motchi_rt_stop_status st{};
            motchi_rt_status r = MOTCHI_RT_PENDING;
            REQUIRE(waitUntil(
                [&] {
                    st.struct_size = sizeof st;
                    r = f.ov->pollStop(&st);
                    return r != MOTCHI_RT_PENDING;
                },
                15000));
            CHECK(r == MOTCHI_RT_OK);
            CHECK(st.state == MOTCHI_RT_STATE_STOPPED);
            queueState->blocker.release();
            break;
        }
    }
    if (recovers) CHECK(f.stop() == MOTCHI_RT_OK);
    CHECK(f.ov->destroyPermitted());
    CHECK(!IsWindow(window));
    CHECK(f.content.detached());
    CHECK(f.gpu.releasing() == f.gpu.created());  // every device the cycle created was released
    CHECK(f.c().deviceCreates == (recovers ? 2u : 1u));  // a stop never creates a device
    CHECK(f.c().deviceLosses == (recovers ? 1u : 0u));
}

// ------------------------------------------------------------------------------------------ watchdog

// Fails the whole process if the run does not finish in time: a hang becomes a failed test, never a stuck CTest slot.
class StressWatchdog {
public:
    explicit StressWatchdog(int ms) {
        thread_ = std::thread([this, ms] {
            std::unique_lock l(mutex_);
            if (!cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return done_; })) {
                std::fprintf(stderr, "WATCHDOG: device-removal stress did not finish within %d ms; failing instead of hanging\n", ms);
                std::fflush(stderr);
                TerminateProcess(GetCurrentProcess(), 4);
            }
        });
    }
    ~StressWatchdog() {
        {
            std::lock_guard l(mutex_);
            done_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    StressWatchdog(const StressWatchdog&) = delete;
    StressWatchdog& operator=(const StressWatchdog&) = delete;

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool done_ = false;
    std::thread thread_;
};

void writeEvidence(const std::string& text) {
    const std::string path = outPath("device-removal-stress-" + args().adapterName + ".txt");
    if (path.empty()) return;
    std::ofstream out(path, std::ios::binary);
    out << text;
}

std::string formatLine(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

}  // namespace

// ------------------------------------------------------------------------------------------ case

namespace {
BOOL WINAPI failHandleCount(HANDLE, PDWORD) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
BOOL WINAPI failMemoryInfo(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD) {
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}
HANDLE WINAPI failSnapshot(DWORD, DWORD) { SetLastError(ERROR_ACCESS_DENIED); return INVALID_HANDLE_VALUE; }
HANDLE WINAPI fakeSnapshot(DWORD, DWORD) { return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1)); }
BOOL WINAPI fakeThreadFirst(HANDLE, LPTHREADENTRY32 entry) {
    entry->th32OwnerProcessID = GetCurrentProcessId();
    return TRUE;
}
BOOL WINAPI failThreadFirst(HANDLE, LPTHREADENTRY32) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
BOOL WINAPI failThreadNext(HANDLE, LPTHREADENTRY32) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
BOOL WINAPI endThreadNext(HANDLE, LPTHREADENTRY32) { SetLastError(ERROR_NO_MORE_FILES); return FALSE; }
BOOL WINAPI fakeClose(HANDLE) { return TRUE; }
BOOL WINAPI failClose(HANDLE) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
BOOL WINAPI failEnumWindows(WNDENUMPROC, LPARAM) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
BOOL WINAPI enumOneWindow(WNDENUMPROC callback, LPARAM context) {
    return callback(reinterpret_cast<HWND>(static_cast<uintptr_t>(1)), context);
}
DWORD WINAPI failWindowProcessId(HWND, LPDWORD pid) { *pid = 0; SetLastError(ERROR_ACCESS_DENIED); return 0; }
DWORD WINAPI fakeWindowProcessId(HWND, LPDWORD pid) { *pid = GetCurrentProcessId(); return 1; }
BOOL WINAPI fakeHandleCount(HANDLE, PDWORD count) { *count = 1; return TRUE; }
BOOL WINAPI fakeMemoryInfo(HANDLE, PPROCESS_MEMORY_COUNTERS counters, DWORD) {
    reinterpret_cast<PROCESS_MEMORY_COUNTERS_EX*>(counters)->PrivateUsage = 1;
    return TRUE;
}

bool samplerRejects(const ProcessSamplingApi& api) {
    ProcSample sample{};
    return !sampleProcess(sample, api);
}
}  // namespace

TEST_CASE("process-sampler-fail-closed") {
    ProcessSamplingApi api;
    api.getHandleCount = &failHandleCount;
    CHECK(samplerRejects(api));

    api = {};
    api.getMemoryInfo = &failMemoryInfo;
    CHECK(samplerRejects(api));

    api = {};
    api.createSnapshot = &failSnapshot;
    CHECK(samplerRejects(api));

    api = {};
    api.createSnapshot = &fakeSnapshot;
    api.threadFirst = &failThreadFirst;
    api.closeHandle = &fakeClose;
    CHECK(samplerRejects(api));

    api = {};
    api.createSnapshot = &fakeSnapshot;
    api.threadFirst = &fakeThreadFirst;
    api.threadNext = &failThreadNext;
    api.closeHandle = &fakeClose;
    CHECK(samplerRejects(api));

    api = {};
    api.createSnapshot = &fakeSnapshot;
    api.threadFirst = &fakeThreadFirst;
    api.threadNext = &endThreadNext;
    api.closeHandle = &failClose;
    CHECK(samplerRejects(api));

    api = {};
    api.enumWindows = &failEnumWindows;
    CHECK(samplerRejects(api));

    api = {};
    api.enumWindows = &enumOneWindow;
    api.windowProcessId = &failWindowProcessId;
    CHECK(samplerRejects(api));

    api = {};
    api.getHandleCount = &fakeHandleCount;
    api.getMemoryInfo = &fakeMemoryInfo;
    api.enumWindows = &enumOneWindow;
    api.windowProcessId = &fakeWindowProcessId;
    ProcSample sample{99, 88, 77, 66};
    CHECK(sampleProcess(sample, api));
    CHECK(sample.handles == 1 && sample.privateBytes == 1 && sample.threads > 0 && sample.windows == 1);
}

TEST_CASE("device-removal-stress") {
    requireAdapter();
    HostWindow host;  // the approved target surface, shared by every cycle
    RunStats stats;
    const StressConfig cfg = stressConfig();
    const int total = kWarmupCycles + cfg.cycles;
    std::string log;
    log += formatLine("# S02 device-removal stress (%s): %d warm-up + %d measured cycles, removedDeviceRetireMs=%u\n",
                      args().adapterName.c_str(), kWarmupCycles, cfg.cycles, cfg.retireMs);

    int index = 0;
    bool ok = true;
    auto runOne = [&]() -> bool {
        const StressPoint p = pointFor(index);
        const auto t0 = std::chrono::steady_clock::now();
        try {
            runCycle(host, p);
        } catch (const RequireFailed&) {
            std::fprintf(stderr, "stress cycle %d (%s) ended by a failed REQUIRE\n", index, pointName(p));
            log += formatLine("cycle %d (%s) FAILED\n", index, pointName(p));
            return false;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        stats.maxCycleMs = std::max(stats.maxCycleMs, ms);
        stats.perPoint[static_cast<int>(p)]++;
        stats.cyclesRun++;
        ++index;
        return true;
    };

    for (int i = 0; ok && i < kWarmupCycles; ++i) ok = runOne();
    sleepMs(300);  // let the warm-up's asynchronous teardown finish before the baseline
    ProcSample base{};
    REQUIRE(sampleProcess(base));
    log += formatLine("baseline after warm-up: handles=%lu private=%.2f MiB threads=%lu windows=%d\n", base.handles,
                      base.privateBytes / 1048576.0, base.threads, base.windows);
    std::printf("baseline: handles=%lu private=%.2f MiB threads=%lu windows=%d\n", base.handles,
                base.privateBytes / 1048576.0, base.threads, base.windows);

    for (int c = 0; ok && c < cfg.cycles; ++c) {
        ok = runOne();
        if (ok && (c + 1) % 10 == 0) {
            ProcSample s{};
            REQUIRE(sampleProcess(s));
            const std::string line = formatLine(
                "cycle %3d/%d: handles=%lu (%+ld) private=%.2f MiB (%+.2f) threads=%lu windows=%d\n", index, total, s.handles,
                static_cast<long>(s.handles) - static_cast<long>(base.handles), s.privateBytes / 1048576.0,
                (static_cast<double>(s.privateBytes) - static_cast<double>(base.privateBytes)) / 1048576.0, s.threads,
                s.windows);
            std::printf("%s", line.c_str());
            std::fflush(stdout);
            log += line;
        }
    }

    // Asynchronous teardown (the last removed device's grace period, driver threads) gets a bounded settle time.
    ProcSample fin{};
    bool finalSamplingSucceeded = true;
    waitUntil(
        [&] {
            if (!sampleProcess(fin)) {
                finalSamplingSucceeded = false;
                return true;
            }
            return fin.threads <= base.threads + kMaxThreadGrowth && fin.windows == base.windows;
        },
        5000);
    REQUIRE(finalSamplingSucceeded);
    REQUIRE(sampleProcess(fin));

    const long long handleGrowth = static_cast<long long>(fin.handles) - static_cast<long long>(base.handles);
    const long long privateGrowth = static_cast<long long>(fin.privateBytes) - static_cast<long long>(base.privateBytes);
    const double maxCycleMs = stats.maxCycleMs;
    CHECK(ok);                                       // every cycle ran to its clean end
    CHECK(stats.cyclesRun == total);
    CHECK(fin.threads <= base.threads + kMaxThreadGrowth);  // thread workers may linger within the documented cap
    CHECK(fin.windows == base.windows);             // no leftover top-level windows
    CHECK(handleGrowth <= kMaxHandleGrowth);        // bounded handle count
    CHECK(privateGrowth <= kMaxPrivateGrowthBytes);  // bounded private memory

    const long long threadGrowth = static_cast<long long>(fin.threads) - static_cast<long long>(base.threads);
    log += formatLine("final: handles=%lu (%+lld) private=%.2f MiB (%+.2f MiB) threads=%lu (%+lld, base %lu) "
                      "windows=%d (base %d)\n",
                       fin.handles, handleGrowth, fin.privateBytes / 1048576.0, privateGrowth / 1048576.0, fin.threads,
                       threadGrowth, base.threads, fin.windows, base.windows);
    log += formatLine("cycles run=%d (idle=%d in-flight=%d surface-change=%d during-stop=%d) max cycle %.1f ms\n",
                       stats.cyclesRun, stats.perPoint[0], stats.perPoint[1], stats.perPoint[2], stats.perPoint[3],
                       maxCycleMs);
    log += formatLine("thresholds: handles <= %+lld, private <= %.2f MiB, threads <= %+lld, windows=baseline\n",
                       kMaxHandleGrowth, kMaxPrivateGrowthBytes / 1048576.0, kMaxThreadGrowth);
    std::printf("%s", log.c_str());
    writeEvidence(log);
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    parseStressArgs(argc, argv);
    installCrashReporterForArgs();
    StressWatchdog watchdog(stressConfig().watchdogMs);
    return runAll(argc, argv);
}
