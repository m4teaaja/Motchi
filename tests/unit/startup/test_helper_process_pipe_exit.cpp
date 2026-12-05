// Copyright (c) 2026 The Motchi authors. MIT License.
// Regression for a frame written just before the helper exits.
// readExact has a deterministic seam (the exit-window hook). readExactBefore has
// no seam and no product change is allowed, so its case is a threaded stress
// with a swept writer delay: it cannot prove the window was hit on every run.
#include "motchi/startup/launch/helper_process.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>

namespace motchi::startup::launch {
struct HelperProcessTestAccess {
    static void bind(HelperProcess& helper, HANDLE read, HANDLE exitObject, uint64_t deadline,
                     HelperProcess::BeforeExitObserve hook, void* context) noexcept {
        helper.parentOutput_ = detail::Handle(read);
        helper.process_ = detail::Handle(exitObject);
        helper.deadline_ = deadline;
        helper.testBeforeExitObserve_ = hook;
        helper.testBeforeExitContext_ = context;
    }
    static void bindBefore(HelperProcess& helper, HANDLE read, HANDLE exitObject) noexcept {
        helper.parentOutput_ = detail::Handle(read);
        helper.process_ = detail::Handle(exitObject);
    }
    static bool readBefore(HelperProcess& helper, uint8_t* bytes, size_t size, uint64_t deadline) noexcept {
        return helper.readExactBefore(bytes, size, deadline);
    }
    static void release(HelperProcess& helper) noexcept {
        helper.parentOutput_ = detail::Handle{};
        helper.process_ = detail::Handle{};
        helper.testBeforeExitObserve_ = nullptr;
        helper.testBeforeExitContext_ = nullptr;
    }
};
}  // namespace motchi::startup::launch

namespace {
using namespace motchi::startup::launch;

constexpr std::array<char, 4> kFrame{'A', 'B', 'C', 'D'};
constexpr unsigned kBeforeTrials = 1'000;
// The reader calls readExactBefore right after arming the writer. The writer
// waits a swept delay, then writes the last frame and signals exit (write before
// signal). Delays that land between readExactBefore's first peek and its exit
// check produce the lost-frame interleaving.
constexpr uint64_t kMaxWriterDelayNs = 2'000;

struct WriterSlot {
    // Trial numbers make the handoff exact: the writer runs each requested trial once and
    // acknowledges it, so neither side can miss a flag that changes back and forth.
    std::atomic<unsigned> requested{0};
    std::atomic<unsigned> completed{0};
    std::atomic<bool> signalFailed{false};
    std::atomic<bool> stop{false};
    HANDLE writeEnd = nullptr;
    HANDLE exitEvent = nullptr;
    std::chrono::nanoseconds delay{0};
};

void writerLoop(WriterSlot& slot) noexcept {
    unsigned served = 0;
    while (true) {
        while (slot.requested.load(std::memory_order_acquire) == served) {
            if (slot.stop.load(std::memory_order_acquire)) return;
            std::this_thread::yield();
        }
        ++served;
        const auto armedAt = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - armedAt < slot.delay) {}
        DWORD written = 0;
        const BOOL wrote = WriteFile(slot.writeEnd, kFrame.data(), static_cast<DWORD>(kFrame.size()), &written, nullptr);
        const BOOL signaled = SetEvent(slot.exitEvent);
        if (!wrote || written != kFrame.size() || !signaled)
            slot.signalFailed.store(true, std::memory_order_release);
        slot.completed.store(served, std::memory_order_release);
    }
}

// Returns the number of trials in which a frame written before exit was lost.
unsigned lostFramesBeforeWindow() {
    WriterSlot slot;
    std::thread writer(writerLoop, std::ref(slot));
    unsigned lost = 0;
    uint32_t rng = 0x9e3779b9u;
    for (unsigned trial = 0; trial < kBeforeTrials; ++trial) {
        HANDLE read = nullptr;
        HANDLE write = nullptr;
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!CreatePipe(&read, &write, nullptr, 0) || !event) {
            ++lost;
            if (event) CloseHandle(event);
            if (read) CloseHandle(read);
            if (write) CloseHandle(write);
            continue;
        }
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        HelperProcess process;
        HelperProcessTestAccess::bindBefore(process, read, event);
        slot.writeEnd = write;
        slot.exitEvent = event;
        slot.delay = std::chrono::nanoseconds(rng % kMaxWriterDelayNs);
        const unsigned request = slot.requested.load(std::memory_order_relaxed) + 1;
        slot.requested.store(request, std::memory_order_release);

        std::array<uint8_t, 4> got{};
        const bool result = HelperProcessTestAccess::readBefore(process, got.data(), got.size(),
                                                                GetTickCount64() + 2'000);
        while (slot.completed.load(std::memory_order_acquire) != request) std::this_thread::yield();
        if (slot.signalFailed.load(std::memory_order_acquire) || !result || std::memcmp(got.data(), kFrame.data(), kFrame.size()) != 0) ++lost;

        HelperProcessTestAccess::release(process);
        CloseHandle(write);
    }
    slot.stop.store(true, std::memory_order_release);
    writer.join();
    return lost;
}

bool runBeforeCase() {
    const unsigned lost = lostFramesBeforeWindow();
    if (lost != 0) {
        std::printf("FAIL readExactBefore-exit-window: %u of %u trials lost a frame written before exit\n",
                    lost, kBeforeTrials);
        return false;
    }
    std::printf("PASS readExactBefore-exit-window: %u trials, no frame written before exit was lost "
                "(stress, not proof every window was hit)\n", kBeforeTrials);
    return true;
}

struct Race final {
    HANDLE writer = nullptr;
    HANDLE exitObject = nullptr;
    bool writeLast = false;
    unsigned fired = 0;
};

// Runs after the reader saw an empty pipe and before it observes the exit.
// The helper's last frame and its exit both happen inside this window.
void lastFrameThenExit(void* context) noexcept {
    auto& race = *static_cast<Race*>(context);
    ++race.fired;
    if (race.writeLast) {
        DWORD written = 0;
        if (!WriteFile(race.writer, kFrame.data(), static_cast<DWORD>(kFrame.size()), &written, nullptr) ||
            written != kFrame.size())
            return;
    }
    (void)SetEvent(race.exitObject);
}

struct Fixture final {
    HANDLE readEnd = nullptr;
    HANDLE writeEnd = nullptr;
    HANDLE exitObject = nullptr;
    bool ok = false;

    Fixture() {
        ok = CreatePipe(&readEnd, &writeEnd, nullptr, 0) != FALSE;
        exitObject = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ok = ok && exitObject != nullptr;
    }
    ~Fixture() {
        if (writeEnd) CloseHandle(writeEnd);
        if (exitObject) CloseHandle(exitObject);
        if (readEnd) CloseHandle(readEnd);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
};

// Returns true when the last frame is drained after exit and a true empty
// exit still fails promptly. Each case builds its own pipe and event.
bool runCase(const char* label, bool writeLast, bool expectBytes) {
    Fixture fixture;
    if (!fixture.ok) {
        std::printf("FAIL %s: could not create pipe or exit event\n", label);
        return false;
    }
    HelperProcess process;
    Race race;
    race.writer = fixture.writeEnd;
    race.exitObject = fixture.exitObject;
    race.writeLast = writeLast;
    const uint64_t start = GetTickCount64();
    HelperProcessTestAccess::bind(process, fixture.readEnd, fixture.exitObject, start + 5'000,
                                  &lastFrameThenExit, &race);
    // Read end and exit object are owned by the HelperProcess from here on.
    fixture.readEnd = nullptr;
    fixture.exitObject = nullptr;

    std::array<uint8_t, 4> got{};
    const bool result = process.readExact(got);
    const uint64_t elapsed = GetTickCount64() - start;
    HelperProcessTestAccess::release(process);

    if (race.fired != 1) {
        std::printf("FAIL %s: exit-window hook fired %u times, expected exactly 1\n", label, race.fired);
        return false;
    }
    if (expectBytes) {
        if (!result || std::memcmp(got.data(), kFrame.data(), kFrame.size()) != 0) {
            std::printf("FAIL %s: frame written before exit was lost (readExact=%d)\n", label, result ? 1 : 0);
            return false;
        }
        std::printf("PASS %s: frame written before exit was drained\n", label);
        return true;
    }
    if (result || elapsed >= 1'000) {
        std::printf("FAIL %s: empty pipe after exit must fail promptly (result=%d, %llu ms)\n", label,
                    result ? 1 : 0, static_cast<unsigned long long>(elapsed));
        return false;
    }
    std::printf("PASS %s: empty pipe after exit fails promptly\n", label);
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= runCase("exit-after-last-frame-drains", true, true);
    ok &= runCase("exit-with-empty-pipe-fails", false, false);
    ok &= runBeforeCase();
    std::printf("RESULT %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
