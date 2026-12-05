// Copyright (c) 2026 The Motchi authors. MIT License.
// Deterministic regression for a frame written just before the helper exits.
// The test drives the real anonymous pipe path of HelperProcess::readExact.
#include "motchi/startup/launch/helper_process.h"

#include <array>
#include <cstdio>
#include <cstring>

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
    std::printf("RESULT %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
