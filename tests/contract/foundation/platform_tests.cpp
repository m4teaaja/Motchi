// Seam tests for client/platform/windows.
#include <cstdio>
#include <string>

#include "motchi/platform/bounded_queue.h"
#include "motchi/platform/clock.h"
#include "motchi/platform/unique_handle.h"
#include "motchi/platform/utf16.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failures;                                                              \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                              \
    } while (0)

void testUniqueHandle() {
    motchi::UniqueHandle empty;
    CHECK(!empty);
    motchi::UniqueHandle invalid(INVALID_HANDLE_VALUE);
    CHECK(!invalid);
    motchi::UniqueHandle ev(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    CHECK(static_cast<bool>(ev));
    HANDLE raw = ev.get();
    motchi::UniqueHandle moved(std::move(ev));
    CHECK(!ev && moved.get() == raw);
    DWORD flags = 0;
    CHECK(GetHandleInformation(raw, &flags) != 0);
    moved.reset();
    CHECK(!moved);
    motchi::UniqueHandle again(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    HANDLE released = again.release();
    CHECK(!again && released != nullptr);
    CHECK(CloseHandle(released) != 0);
}

void testClock() {
    using motchi::core::Clock;
    const uint64_t a = Clock::nanoseconds();
    Sleep(2);
    const uint64_t b = Clock::nanoseconds();
    CHECK(b > a);
    CHECK(Clock::frequency() > 0);
    CHECK(Clock::ticksToNs(Clock::frequency()) == 1000000000ull);
    CHECK(Clock::ticksToNs(0) == 0 && Clock::ticksToNs(-5) == 0);
    // No overflow far beyond a naive ticks * 1e9 product.
    CHECK(Clock::ticksToNs(Clock::frequency() * 1000000) == 1000000ull * 1000000000ull);
}

void testUtf16() {
    using namespace motchi::utf;
    const std::string s = "D:/Motchi \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    const auto w = toWideStrict(s, 1024);
    CHECK(w.has_value());
    if (w) {
        const auto back = fromWideStrict(*w, 1024);
        CHECK(back && *back == s);
    }
    CHECK(!toWideStrict("\xC0\x80", 16));
    CHECK(!toWideStrict(std::string("a\0b", 3), 16));
    CHECK(!toWideStrict(std::string(17, 'a'), 16));
    CHECK(toWideStrict("", 16).value_or(L"x").empty());
    const wchar_t lone[] = {0xD800, 0};
    CHECK(!fromWideStrict(lone, 16));
    CHECK(toWide("\xFF") == L"\xFFFD");  // lossy display conversion
    CHECK(fromWide(L"abc") == "abc");
}

struct Item {
    int value = 0;
};

void testBoundedQueue() {
    motchi::core::BoundedQueue<Item, 8, 2> q;  // 6 ordinary slots, 2 reserved for critical items
    CHECK(q.valid());
    for (int i = 0; i < 6; ++i) CHECK(q.push(Item{i}));
    CHECK(!q.push(Item{99}));          // ordinary rejected once only the reserve remains
    CHECK(q.dropped() == 1);
    CHECK(q.push(Item{100}, true));    // critical release still fits
    CHECK(q.push(Item{101}, true));
    CHECK(!q.push(Item{102}, true));   // queue full
    CHECK(q.criticalDropped() == 1);
    Item out[16];
    CHECK(q.drain(out, 16) == 8);
    CHECK(out[0].value == 0 && out[6].value == 100 && out[7].value == 101);
    CHECK(q.size() == 0);
    // Coalescing merges into the newest queued item without changing order.
    q.push(Item{1});
    q.push(Item{2}, false, [](Item& last, const Item& in) {
        last.value += in.value;
        return true;
    });
    CHECK(q.drain(out, 16) == 1 && out[0].value == 3);
    CHECK(WaitForSingleObject(q.event(), 0) == WAIT_OBJECT_0);  // producer woke the consumer
}

}  // namespace

int main() {
    testUniqueHandle();
    testClock();
    testUtf16();
    testBoundedQueue();
    std::printf("platform windows: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
