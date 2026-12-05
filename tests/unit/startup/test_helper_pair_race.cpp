// Copyright (c) 2026 The Motchi authors. MIT License.
// Manual local smoke only: repeated start/stop races against the real helper pair
// (HelperProcess + motchi_provisioner.exe). Not part of aggregate CTest.
//
// Categories, rotated per main iteration:
//   PreStart        stop requested before start: start must fail and spawn nothing
//   MidStart        stop requested from a second thread after a varied delay
//   Teardown        successful start, then teardown immediately or after a short delay
//   DoubleTeardown  successful start, teardown, then a second teardown (stop-once)
//
// The public Cancellation object exposes no request method; only friend classes set
// its lifecycle. The stop used here is HelperProcess::requestStop(), the public
// terminal latch that every bounded start/read loop checks.
#include "motchi/platform/win32.h"
#include "motchi/startup/launch/helper_process.h"
#include "motchi_helper_identity.h"

#include <tlhelp32.h>
#include <wchar.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using namespace motchi::startup;
using namespace motchi::startup::launch;

constexpr uint32_t kMainIterations = 48;  // 12 per category
constexpr uint32_t kWarmupIterations = 3;
constexpr uint32_t kChildWaitMs = 5'000;
constexpr uint32_t kExitWaitMs = 5'000;
constexpr uint64_t kHangLimitMs = 45'000;
constexpr long long kMaxHandleGrowth = 8;
constexpr long long kMaxThreadGrowth = 2;

enum class Category : uint32_t { PreStart = 0, MidStart, Teardown, DoubleTeardown, Count };
constexpr const char* kCategoryNames[] = {"pre-start-stop", "mid-start-stop", "teardown", "double-teardown"};

struct Tally {
    int iterations = 0;
    int started = 0;
    int cancelled = 0;
    int startedDespiteStop = 0;  // stop was issued, but start had already completed
    int immediate = 0;
    int delayed = 0;
};

struct Handle final {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
};

bool fail(uint32_t index, const char* category, const char* what) {
    std::printf("FAIL iteration %u (%s): %s\n", index, category, what);
    std::fflush(stdout);
    return false;
}

// Lists live helper processes whose parent is this process.
bool listHelperChildren(std::vector<DWORD>& out) {
    out.clear();
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.value == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    const DWORD self = GetCurrentProcessId();
    for (BOOL more = Process32FirstW(snapshot.value, &entry); more; more = Process32NextW(snapshot.value, &entry)) {
        if (entry.th32ParentProcessID == self && _wcsicmp(entry.szExeFile, L"motchi_provisioner.exe") == 0)
            out.push_back(entry.th32ProcessID);
    }
    return true;
}

// True only when a snapshot was taken and no helper child of this process remains.
bool waitNoHelperChildren(uint32_t timeoutMs, std::vector<DWORD>& remaining) {
    const uint64_t end = GetTickCount64() + timeoutMs;
    for (;;) {
        if (!listHelperChildren(remaining)) return false;
        if (remaining.empty()) return true;
        if (GetTickCount64() >= end) return false;
        Sleep(10);
    }
}

bool threadCount(DWORD& count) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (snapshot.value == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    const DWORD self = GetCurrentProcessId();
    count = 0;
    for (BOOL more = Thread32First(snapshot.value, &entry); more; more = Thread32Next(snapshot.value, &entry)) {
        if (entry.th32OwnerProcessID == self) ++count;
    }
    return true;
}

bool handleCount(DWORD& count) {
    return GetProcessHandleCount(GetCurrentProcess(), &count) != FALSE;
}

StartupLaunchContext makeContext(uint32_t index) {
    StartupLaunchContext context{};
    const uint64_t now = GetTickCount64();
    context.hostEpochStartMs = now;
    context.hostDeadlineMs = now + 30'000;
    context.pairId = 0x4d54535100000000ull | static_cast<uint64_t>(index + 1u);  // fresh per iteration
    context.generation = 1;
    context.profile = 1;
    for (size_t i = 0; i < context.nonce.size(); ++i) {
        context.nonce[i] = static_cast<uint8_t>((static_cast<uint32_t>(index) * 17u + static_cast<uint32_t>(i)) % 255u + 1u);
    }
    return context;
}

// Checks the state of a started helper after the public teardown path ran, and that
// the observed process object signaled within the bound.
bool verifyTornDown(uint32_t index, const char* category, HelperProcess& helper, HANDLE observed) {
    if (helper.running() || helper.quarantined()) return fail(index, category, "running() or quarantined after teardown");
    if (observed && WaitForSingleObject(observed, kExitWaitMs) != WAIT_OBJECT_0)
        return fail(index, category, "helper process did not signal exit within bound");
    std::vector<DWORD> remaining;
    if (!waitNoHelperChildren(kChildWaitMs, remaining)) {
        std::printf("  remaining helper pids:");
        for (DWORD pid : remaining) std::printf(" %lu", static_cast<unsigned long>(pid));
        std::printf("\n");
        return fail(index, category, "helper child still present after teardown");
    }
    return true;
}

// Starts a verified helper, observes its pid with a handle taken before teardown,
// and returns the observation handle through `observed`.
bool startedHelperWasObserved(uint32_t index, const char* category, HelperProcess& helper, Handle& observed) {
    const DWORD pid = helper.processId();
    if (pid == 0) return fail(index, category, "started helper reports no process id");
    observed.value = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!observed.value) return fail(index, category, "cannot open started helper for observation");
    if (!helper.running()) return fail(index, category, "running() false right after successful start");
    return true;
}

bool checkReceipt(uint32_t index, const char* category, const PipeV2Reader& reader, uint64_t pairId) {
    const auto pair = reader.receipt();
    if (pair.id != pairId || pair.major != MOTCHI_SP_V2_MAJOR || pair.helloSequence != 1 ||
        pair.firstOperationGeneration != 1)
        return fail(index, category, "handshake receipt does not match the fresh pair");
    return true;
}

// One start attempt with a second-thread stop request after `delayMs`.
// `issuedBeforeReturn` reports whether requestStop ran before start returned.
void startWithDelayedStop(const StartupLaunchContext& context, PipeV2Reader& reader, Cancellation& cancellation,
                          HelperProcess& helper, uint64_t delayMs, bool& started, bool& issuedBeforeReturn,
                          uint64_t& elapsedMs) {
    std::mutex mutex;
    std::condition_variable wake;
    bool finished = false;
    bool issued = false;
    std::thread stopper([&] {
        std::unique_lock<std::mutex> lock(mutex);
        if (!wake.wait_for(lock, std::chrono::milliseconds(delayMs), [&] { return finished; })) {
            helper.requestStop();
            issued = true;
        }
    });
    const auto began = std::chrono::steady_clock::now();
    started = helper.start(context, reader, cancellation);
    elapsedMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    {
        std::lock_guard<std::mutex> lock(mutex);
        finished = true;
        issuedBeforeReturn = issued;
    }
    wake.notify_one();
    stopper.join();
}

bool runIteration(uint32_t index, Category category, uint32_t variant, uint64_t midDelayMs, Tally& tally) {
    const char* name = kCategoryNames[static_cast<uint32_t>(category)];
    ++tally.iterations;

    std::vector<DWORD> leftover;
    if (!waitNoHelperChildren(kChildWaitMs, leftover)) return fail(index, name, "stale helper child before iteration");

    const StartupLaunchContext context = makeContext(index);
    PipeV2Reader reader(context.pairId);
    Cancellation cancellation;
    HelperProcess helper;

    switch (category) {
    case Category::PreStart: {
        helper.requestStop();
        const bool started = helper.start(context, reader, cancellation);
        if (started) return fail(index, name, "start succeeded after a stop was requested before start");
        if (helper.running() || helper.quarantined()) return fail(index, name, "running() after rejected start");
        std::vector<DWORD> remaining;
        if (!waitNoHelperChildren(kChildWaitMs, remaining)) return fail(index, name, "helper spawned despite pre-start stop");
        ++tally.cancelled;
        return true;
    }
    case Category::MidStart: {
        bool started = false;
        bool issued = false;
        uint64_t elapsed = 0;
        startWithDelayedStop(context, reader, cancellation, helper, midDelayMs, started, issued, elapsed);
        if (elapsed >= kHangLimitMs) return fail(index, name, "start exceeded the hang bound");
        if (!started) {
            if (!issued) return fail(index, name, "start failed without a stop request (unexpected failure)");
            if (helper.running() || helper.quarantined()) return fail(index, name, "running() after cancelled start");
            std::vector<DWORD> remaining;
            if (!waitNoHelperChildren(kChildWaitMs, remaining)) {
                std::printf("  remaining helper pids:");
                for (DWORD pid : remaining) std::printf(" %lu", static_cast<unsigned long>(pid));
                std::printf("\n");
                return fail(index, name, "helper child survived cancelled start");
            }
            ++tally.cancelled;
            return true;
        }
        if (!checkReceipt(index, name, reader, context.pairId)) return false;
        Handle observed;
        if (!startedHelperWasObserved(index, name, helper, observed)) return false;
        ++tally.started;
        if (issued) ++tally.startedDespiteStop;
        if (!helper.terminate()) return fail(index, name, "terminate returned false for a started helper");
        return verifyTornDown(index, name, helper, observed.value);
    }
    case Category::Teardown: {
        const bool started = helper.start(context, reader, cancellation);
        if (!started) return fail(index, name, "unexpected start failure");
        if (!checkReceipt(index, name, reader, context.pairId)) return false;
        Handle observed;
        if (!startedHelperWasObserved(index, name, helper, observed)) return false;
        ++tally.started;
        if (variant % 2 == 0) {
            ++tally.immediate;
        } else {
            ++tally.delayed;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!helper.running()) return fail(index, name, "helper not running after short delay");
        }
        if (!helper.terminate()) return fail(index, name, "terminate returned false for a started helper");
        return verifyTornDown(index, name, helper, observed.value);
    }
    case Category::DoubleTeardown: {
        const bool started = helper.start(context, reader, cancellation);
        if (!started) return fail(index, name, "unexpected start failure");
        if (!checkReceipt(index, name, reader, context.pairId)) return false;
        Handle observed;
        if (!startedHelperWasObserved(index, name, helper, observed)) return false;
        ++tally.started;
        if (!helper.terminate()) return fail(index, name, "first terminate returned false");
        if (!verifyTornDown(index, name, helper, observed.value)) return false;
        if (!helper.terminate()) return fail(index, name, "second terminate on torn-down object returned false");
        if (helper.running() || helper.quarantined()) return fail(index, name, "running() after second teardown");
        return true;
    }
    case Category::Count:
        break;
    }
    return fail(index, name, "unknown category");
}

uint64_t medianOf(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

}  // namespace

int main() {
    std::array<wchar_t, 32768> module{};
    const DWORD moduleLength = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (moduleLength == 0 || moduleLength >= module.size()) return 10;
    std::wstring helperPath(module.data(), moduleLength);
    const size_t slash = helperPath.find_last_of(L'\\');
    if (slash == std::wstring::npos) return 11;
    helperPath.resize(slash + 1);
    helperPath += L"motchi_provisioner.exe";
    {
        VerifiedImagePin image;
        if (!VerifiedImagePin::openFixedImage(helperPath, kMotchiHelperSHA256, kMotchiHelperLength, image)) return 12;
    }

    // Warm-up measures the typical successful start time used to place stop delays.
    std::vector<uint64_t> warmTimes;
    for (uint32_t w = 0; w < kWarmupIterations; ++w) {
        const uint32_t index = 1000u + w;
        const StartupLaunchContext context = makeContext(index);
        PipeV2Reader reader(context.pairId);
        Cancellation cancellation;
        HelperProcess helper;
        const auto began = std::chrono::steady_clock::now();
        if (!helper.start(context, reader, cancellation)) {
            fail(index, "warm-up", "start failed");
            return 1;
        }
        warmTimes.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()));
        if (!helper.terminate() || helper.running()) {
            fail(index, "warm-up", "teardown did not complete");
            return 1;
        }
        std::vector<DWORD> remaining;
        if (!waitNoHelperChildren(kChildWaitMs, remaining)) {
            fail(index, "warm-up", "helper child survived teardown");
            return 1;
        }
    }
    const uint64_t typicalMs = std::max<uint64_t>(1, medianOf(warmTimes));

    DWORD handlesWarm = 0;
    DWORD threadsWarm = 0;
    if (!handleCount(handlesWarm) || !threadCount(threadsWarm)) {
        std::printf("FAIL cannot read process handle/thread counts\n");
        return 1;
    }

    // MidStart stop delays: 0 ms up to beyond the typical start time.
    const std::array<uint64_t, 12> midDelays{0, 1, 2, 5, 10, 20, 40, 80,
                                             typicalMs / 2, typicalMs, typicalMs * 2, typicalMs * 4 + 50};

    std::array<Tally, static_cast<size_t>(Category::Count)> tallies{};
    for (uint32_t i = 0; i < kMainIterations; ++i) {
        const auto category = static_cast<Category>(i % 4);
        const uint32_t variant = i / 4;
        const uint64_t delay = midDelays[variant % midDelays.size()];
        Tally& tally = tallies[static_cast<size_t>(category)];
        if (!runIteration(i, category, variant, delay, tally)) return 1;
    }

    DWORD handlesEnd = 0;
    DWORD threadsEnd = 0;
    if (!handleCount(handlesEnd) || !threadCount(threadsEnd)) {
        std::printf("FAIL cannot read process handle/thread counts at end\n");
        return 1;
    }
    const long long handleGrowth = static_cast<long long>(handlesEnd) - static_cast<long long>(handlesWarm);
    const long long threadGrowth = static_cast<long long>(threadsEnd) - static_cast<long long>(threadsWarm);

    int totalStarted = 0;
    int totalCancelled = 0;
    std::printf("iterations=%u warmup=%u typical_start_ms=%llu\n", kMainIterations, kWarmupIterations,
                static_cast<unsigned long long>(typicalMs));
    for (size_t c = 0; c < tallies.size(); ++c) {
        const Tally& t = tallies[c];
        totalStarted += t.started;
        totalCancelled += t.cancelled;
        std::printf("  %-16s n=%d started=%d cancelled=%d started_despite_stop=%d immediate=%d delayed=%d\n",
                    kCategoryNames[c], t.iterations, t.started, t.cancelled, t.startedDespiteStop, t.immediate,
                    t.delayed);
    }
    std::printf("started=%d cancelled=%d\n", totalStarted, totalCancelled);
    std::printf("handles warm=%lu end=%lu growth=%lld limit=%lld\n", static_cast<unsigned long>(handlesWarm),
                static_cast<unsigned long>(handlesEnd), handleGrowth, kMaxHandleGrowth);
    std::printf("threads warm=%lu end=%lu growth=%lld limit=%lld\n", static_cast<unsigned long>(threadsWarm),
                static_cast<unsigned long>(threadsEnd), threadGrowth, kMaxThreadGrowth);

    for (size_t c = 0; c < tallies.size(); ++c) {
        if (tallies[c].iterations == 0) {
            std::printf("FAIL category never ran: %s\n", kCategoryNames[c]);
            return 1;
        }
    }
    if (tallies[static_cast<size_t>(Category::MidStart)].cancelled == 0) {
        std::printf("FAIL mid-start stop never landed before start returned (race proves nothing)\n");
        return 1;
    }
    if (handleGrowth > kMaxHandleGrowth || threadGrowth > kMaxThreadGrowth) {
        std::printf("FAIL handle or thread count grew beyond bound\n");
        return 1;
    }
    std::printf("RESULT PASS\n");
    return 0;
}
