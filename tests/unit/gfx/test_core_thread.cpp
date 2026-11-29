// Unit tests for motchi/core/thread.h (portable start record of the pinned thread). Independently authored.
#include <memory>
#include <stdexcept>
#include <thread>

#include "gfx_test.h"
#include "motchi/core/thread.h"

using motchi::core::ThreadStart;

namespace {
struct Witness {
    int* destroyed;
    explicit Witness(int* d) : destroyed(d) {}
    ~Witness() { ++*destroyed; }
};
}  // namespace

TEST_CASE("thread start: runs the body once and keeps the name") {
    int runs = 0;
    auto start = ThreadStart::make([&runs] { ++runs; }, "motchi-overlay");
    REQUIRE(start != nullptr);
    CHECK(start->name() == "motchi-overlay");
    CHECK(ThreadStart::run(std::move(start)) == ThreadStart::Outcome::Completed);
    CHECK(runs == 1);
}

TEST_CASE("thread start: captures are destroyed before run returns") {
    int destroyed = 0;
    bool aliveDuringBody = false;
    {
        auto w = std::make_shared<Witness>(&destroyed);
        auto start = ThreadStart::make([w, &aliveDuringBody, &destroyed] { aliveDuringBody = destroyed == 0; }, "t");
        w.reset();  // the body holds the last reference
        REQUIRE(start != nullptr);
        CHECK(destroyed == 0);
        ThreadStart::run(std::move(start));
        // Nothing of the module may run after run() returns: the capture is already gone.
        CHECK(destroyed == 1);
    }
    CHECK(aliveDuringBody);
    CHECK(destroyed == 1);
}

TEST_CASE("thread start: exceptions never escape and captures are still released") {
    int destroyed = 0;
    auto w = std::make_shared<Witness>(&destroyed);
    auto start = ThreadStart::make([w] { throw std::runtime_error("boom"); }, "t");
    w.reset();
    CHECK(ThreadStart::run(std::move(start)) == ThreadStart::Outcome::Threw);
    CHECK(destroyed == 1);
    auto start2 = ThreadStart::make([] { throw 42; }, "t");
    CHECK(ThreadStart::run(std::move(start2)) == ThreadStart::Outcome::Threw);
}

TEST_CASE("thread start: empty body and null record are harmless") {
    CHECK(ThreadStart::run(nullptr) == ThreadStart::Outcome::Completed);
    auto start = ThreadStart::make(nullptr, "");
    REQUIRE(start != nullptr);
    CHECK(ThreadStart::run(std::move(start)) == ThreadStart::Outcome::Completed);
}

TEST_CASE("thread start: the record carries a platform token to another thread") {
    int token = 0;
    int ran = 0;
    auto start = ThreadStart::make([&ran] { ++ran; }, "t");
    start->platformToken = &token;
    void* seen = nullptr;
    std::thread th([s = std::move(start), &seen]() mutable {
        seen = s->platformToken;
        ThreadStart::run(std::move(s));
    });
    th.join();
    CHECK(seen == &token);
    CHECK(ran == 1);
}

MOTCHI_GFX_TEST_MAIN()
