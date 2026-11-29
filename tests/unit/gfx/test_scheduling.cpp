// Unit tests for the frame scheduler and the GPU recovery policy (pure logic, no GPU). Independently authored;
// A's frame-scheduler regression test was read for behavior only.
#include <cmath>

#include "gfx_test.h"
#include "motchi/overlay/frame_scheduler.h"
#include "motchi/overlay/recovery_policy.h"

using namespace motchi::overlay;
using Status = motchi::gfx::Renderer::Status;
using Action = RecoveryPolicy::Action;

TEST_CASE("scheduler: a request before the frame limit is deferred, not dropped") {
    FrameScheduler s;
    s.setInterval(1.0 / 30.0);
    CHECK(!s.pending() && s.wakeAt() == 0.0);
    s.request();
    CHECK(s.due(0.0));
    s.presented(0.0);
    CHECK(!s.pending() && s.wakeAt() == 0.0);  // settled: nothing to wake for
    s.request();
    CHECK(!s.due(0.010));
    CHECK(std::fabs(s.wakeAt() - 1.0 / 30.0) < 1e-9);
    CHECK(s.due(1.0 / 30.0 - 0.0004));  // slack
    s.presented(1.0 / 30.0);
    s.request();
    s.retryAt(0.2);  // the GPU was busy: the request survives
    CHECK(!s.due(0.1) && s.pending());
    CHECK(s.due(0.2));
    s.presented(0.2);
    CHECK(s.wakeAt() == 0.0);
}

TEST_CASE("scheduler: many requests coalesce into one frame") {
    FrameScheduler s;
    s.setInterval(1.0 / 60.0);
    int frames = 0;
    for (int i = 0; i < 1000; ++i) s.request();
    if (s.due(1.0)) {
        s.presented(1.0);
        ++frames;
    }
    CHECK(frames == 1);
    CHECK(!s.pending());
}

TEST_CASE("scheduler: interval floor and reset") {
    FrameScheduler s;
    s.setInterval(0);
    CHECK(s.interval() == 1.0 / 1000.0);
    s.request();
    s.presented(5.0);
    s.request();
    s.reset();
    CHECK(!s.pending() && s.wakeAt() == 0 && !s.due(100.0));
}

TEST_CASE("recovery: busy retries quickly, then backs off and warns once after a stall") {
    RecoveryPolicy p;
    auto d = p.onFrameStatus(Status::Busy, 10.0);
    CHECK(d.action == Action::Retry && std::fabs(d.at - 10.004) < 1e-9 && !d.warnStall);
    d = p.onFrameStatus(Status::Busy, 14.0);
    CHECK(std::fabs(d.at - 14.004) < 1e-9 && !d.warnStall);
    d = p.onFrameStatus(Status::Busy, 15.5);
    CHECK(d.warnStall && std::fabs(d.at - 15.75) < 1e-9);
    d = p.onFrameStatus(Status::Busy, 16.0);
    CHECK(!d.warnStall && d.action == Action::Retry);
    CHECK(p.consecutiveFailures() == 0);  // busy is not a failure: never recreates the device
    p.onFrameOk();
    CHECK(p.busySince() == 0);
}

TEST_CASE("recovery: OOM and errors back off linearly and recreate the device after 5") {
    RecoveryPolicy p;
    for (int i = 1; i <= 5; ++i) {
        const auto d = p.onFrameStatus(i % 2 ? Status::OutOfMemory : Status::Error, 1.0);
        CHECK(d.action == Action::Retry);
        CHECK(std::fabs(d.at - (1.0 + 0.05 * i)) < 1e-9);
    }
    CHECK(p.onFrameStatus(Status::OutOfMemory, 2.0).action == Action::LoseDevice);
    p.onFrameOk();
    CHECK(p.consecutiveFailures() == 0);
    CHECK(p.onFrameStatus(Status::OutOfMemory, 3.0).action == Action::Retry);
}

TEST_CASE("recovery: surface loss recreates the swap chain, then the device") {
    RecoveryPolicy p;
    for (int i = 1; i <= 5; ++i) {
        const auto d = p.onFrameStatus(Status::SurfaceLost, 0.0);
        CHECK(d.action == Action::RecreateSurfaceThenRetry);
        CHECK(std::fabs(d.at - 0.02 * i) < 1e-9);
    }
    CHECK(p.onFrameStatus(Status::SurfaceLost, 0.0).action == Action::LoseDevice);
}

TEST_CASE("recovery: device loss retries at once; recreation backs off exponentially and is bounded") {
    RecoveryPolicy p;
    CHECK(p.onFrameStatus(Status::DeviceLost, 0.0).action == Action::LoseDevice);
    auto d = p.onDeviceLost(1.0);
    CHECK(d.action == Action::Retry && d.at == 1.0);
    const double expected[] = {0.5, 1.0, 2.0, 4.0, 8.0, 8.0};
    for (int i = 0; i < 6; ++i) {
        d = p.onRecreateFailed(1.0);
        CHECK(d.action == Action::Retry);
        CHECK(std::fabs(d.at - (1.0 + expected[i])) < 1e-9);
    }
    CHECK(p.onRecreateFailed(1.0).action == Action::Disable);  // 7th failure: bounded
}

TEST_CASE("recovery: the device-loss budget disables after repeated losses in the window") {
    RecoveryPolicy p;
    for (int i = 0; i < 5; ++i) {
        CHECK(p.onDeviceLost(10.0 + i).action == Action::Retry);
        p.onRecreated();
    }
    CHECK(p.lossesInWindow(15.0) == 5);
    CHECK(p.onDeviceLost(15.0).action == Action::Disable);
    // Losses spread beyond the window do not accumulate.
    RecoveryPolicy q;
    for (int i = 0; i < 20; ++i) CHECK(q.onDeviceLost(200.0 * i).action == Action::Retry);
    CHECK(q.lossesInWindow(200.0 * 19) == 1);
}

TEST_CASE("recovery: limits are configurable") {
    RecoveryLimits l;
    l.maxGpuRetries = 1;
    l.maxDeviceLosses = 0;
    RecoveryPolicy p(l);
    CHECK(p.onDeviceLost(0).action == Action::Disable);
    l.maxDeviceLosses = 5;
    RecoveryPolicy r(l);
    CHECK(r.onRecreateFailed(0).action == Action::Retry);
    CHECK(r.onRecreateFailed(0).action == Action::Disable);
}

MOTCHI_GFX_TEST_MAIN()
