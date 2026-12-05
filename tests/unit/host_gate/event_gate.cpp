// Copyright (c) 2026 The Motchi authors. MIT License.
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "motchi/host/event_gate.h"
#include "motchi/runtime_v1_reference.h"

namespace {
void check(bool value, const char* expression, int line) {
    if (!value) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
        std::exit(1);
    }
}
#define CHECK(value) check((value), #value, __LINE__)

struct FakeWindow final : motchi::host::WindowPort {
    bool acquireCapture() noexcept override { return true; }
    void restoreCapture() noexcept override {}
    void closeWindow() noexcept override { ++closes; }
    uint32_t closes = 0;
};

struct FakeRuntime {
    const motchi_rt_host_v1* host = nullptr;
    motchi::host::FrameGate* gate = nullptr;
    uint64_t generation = 0;
    uint64_t surfaceGeneration = 0;
    uint64_t approvedWindow = 0;
    uint32_t frames = 0;
    uint32_t surfaces = 0;
    uint32_t stops = 0;
    uint32_t destroys = 0;
    bool alive = false;
    bool sendNestedEvents = false;
    motchi_rt_status stopResult = MOTCHI_RT_PENDING;
    motchi_rt_surface_info lastSurface{};
    motchi::host::SurfaceFacts nestedFacts{};

    static inline FakeRuntime* current = nullptr;

    static motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info,
                                                  motchi_rt_query_result* out) {
        if (motchi_rt_validate_query_info(info) != MOTCHI_RT_OK) return MOTCHI_RT_E_INVALID_ARGUMENT;
        motchi_rt_negotiated negotiated{};
        const auto status = motchi_rt_negotiate_v1(info->host, &api, &negotiated);
        return status == MOTCHI_RT_OK ? motchi_rt_write_query_result(out, &negotiated) : status;
    }

    static motchi_rt_status MOTCHI_RT_CALL create(const motchi_rt_create_info* info,
                                                   motchi_rt_instance** out) {
        auto& self = *current;
        if (self.alive || motchi_rt_validate_create_info(info) != MOTCHI_RT_OK)
            return MOTCHI_RT_E_INVALID_ARGUMENT;
        self.host = info->host;
        self.approvedWindow = info->surface_handle;
        self.surfaceGeneration = 0;
        self.stopResult = MOTCHI_RT_PENDING;
        self.alive = true;
        *out = reinterpret_cast<motchi_rt_instance*>(&self);
        return MOTCHI_RT_OK;
    }

    static FakeRuntime& get(motchi_rt_instance* instance) {
        auto& self = *reinterpret_cast<FakeRuntime*>(instance);
        CHECK(self.alive);
        return self;
    }

    static motchi_rt_status MOTCHI_RT_CALL initialize(motchi_rt_instance* instance,
                                                       const motchi_rt_init_info* info) {
        auto& self = get(instance);
        self.generation = info->instance_generation;
        return MOTCHI_RT_PENDING;
    }

    static motchi_rt_status MOTCHI_RT_CALL surface(motchi_rt_instance* instance,
                                                    const motchi_rt_surface_info* info) {
        auto& self = get(instance);
        const auto status = motchi_rt_validate_surface(info, self.approvedWindow, self.surfaceGeneration);
        if (status != MOTCHI_RT_OK) return status;
        self.surfaceGeneration = info->generation;
        self.lastSurface = *info;
        ++self.surfaces;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL frame(motchi_rt_instance* instance, uint64_t surfaceId) {
        auto& self = get(instance);
        if (surfaceId != self.surfaceGeneration) return MOTCHI_RT_E_STALE_GENERATION;
        ++self.frames;
        if (std::exchange(self.sendNestedEvents, false)) {
            CHECK(!self.gate->frame(50, 0));
            CHECK(self.gate->surface(self.nestedFacts) == motchi::host::SurfaceResult::Deferred);
        }
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL input(motchi_rt_instance*, const motchi_rt_input_batch*) {
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL capture(motchi_rt_instance*, const motchi_rt_capture_info*) {
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL sample(motchi_rt_instance*, const motchi_rt_frame_sample*) {
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL stop(motchi_rt_instance* instance, uint32_t) {
        ++get(instance).stops;
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL poll(motchi_rt_instance* instance, motchi_rt_stop_status* out) {
        auto& self = get(instance);
        const uint32_t state = self.stopResult == MOTCHI_RT_OK ? MOTCHI_RT_STATE_STOPPED :
                               self.stopResult == MOTCHI_RT_E_QUIESCENCE_TIMEOUT ? MOTCHI_RT_STATE_QUARANTINED :
                               MOTCHI_RT_STATE_STOPPING;
        *out = {sizeof(*out), state, self.stopResult, 0, 0};
        return self.stopResult;
    }
    static motchi_rt_status MOTCHI_RT_CALL destroy(motchi_rt_instance* instance) {
        auto& self = get(instance);
        CHECK(self.stopResult == MOTCHI_RT_OK);
        ++self.destroys;
        self.alive = false;
        self.host = nullptr;
        return MOTCHI_RT_OK;
    }
    void ready() const { host->readiness(host->context, generation, MOTCHI_RT_OK); }

    static const motchi_rt_api_v1 api;
};

const motchi_rt_api_v1 FakeRuntime::api{{sizeof(FakeRuntime::api), MOTCHI_RT_ABI_MAJOR, MOTCHI_RT_ABI_MINOR,
    0, 0, 0}, query, create, initialize, surface, frame, input, capture, sample, stop, poll, destroy};

struct Fixture {
    Fixture() : session(FakeRuntime::api, window), gate(session, kWindow) {
        FakeRuntime::current = &runtime;
        runtime.gate = &gate;
        CHECK(session.start(kWindow, "C:\\MotchiTest", 1000) == MOTCHI_RT_PENDING);
        runtime.ready();
        session.pump();
        CHECK(session.state() == MOTCHI_RT_STATE_READY);
    }
    ~Fixture() {
        if (runtime.alive) {
            runtime.stopResult = MOTCHI_RT_OK;
            motchi::host::TeardownGate teardown(session);
            teardown.requestStop();
            teardown.pump();
        }
        FakeRuntime::current = nullptr;
    }
    static constexpr uint64_t kWindow = 71;
    FakeRuntime runtime;
    FakeWindow window;
    motchi::host::Session session;
    motchi::host::FrameGate gate;
};

motchi::host::SurfaceFacts facts(uint32_t width = 1920, uint32_t fbWidth = 1920) {
    return {Fixture::kWindow, width, 1080, fbWidth, 1080, 96, 96, true, true, false};
}

void surfaceRules() {
    Fixture test;
    CHECK(test.gate.surface(facts()) == motchi::host::SurfaceResult::Published);
    CHECK(test.gate.surface(facts()) == motchi::host::SurfaceResult::Unchanged);
    CHECK(test.runtime.surfaces == 1);

    auto invalid = facts(1280, 1280);
    invalid.dpiX = 0;
    CHECK(test.gate.surface(invalid) == motchi::host::SurfaceResult::Rejected);
    CHECK(test.gate.surfaces().lastStatus() == MOTCHI_RT_E_INVALID_ARGUMENT);
    invalid.dpiX = 96;
    CHECK(test.gate.surface(invalid) == motchi::host::SurfaceResult::Published);

    CHECK(test.gate.surface(facts(1921, 1920)) == motchi::host::SurfaceResult::Published);
    CHECK(test.gate.surface(facts(16384, 16384)) == motchi::host::SurfaceResult::Published);
    CHECK(test.gate.surface(facts(16385, 16385)) == motchi::host::SurfaceResult::Rejected);
    auto dpiEdge = facts(16384, 16384);
    dpiEdge.dpiX = 48;
    dpiEdge.dpiY = 960;
    CHECK(test.gate.surface(dpiEdge) == motchi::host::SurfaceResult::Published);
    dpiEdge.dpiX = 47;
    CHECK(test.gate.surface(dpiEdge) == motchi::host::SurfaceResult::Rejected);
    const uint32_t beforeReject = test.runtime.surfaces;
    CHECK(test.gate.surface(facts(1924, 1920)) == motchi::host::SurfaceResult::Rejected);
    CHECK(test.runtime.surfaces == beforeReject);
    CHECK(test.gate.surface(facts(1924, 1923)) == motchi::host::SurfaceResult::Published);

    auto changedHandle = facts();
    changedHandle.window++;
    CHECK(test.gate.surface(changedHandle) == motchi::host::SurfaceResult::RestartRequired);
    CHECK(test.runtime.surfaces == beforeReject + 1);

    auto minimized = facts();
    minimized.minimized = true;
    CHECK(test.gate.surface(minimized) == motchi::host::SurfaceResult::Published);
    CHECK(test.runtime.lastSurface.client_width == 0 && test.runtime.lastSurface.client_height == 0);
    CHECK(test.runtime.lastSurface.framebuffer_width == 0 && test.runtime.lastSurface.framebuffer_height == 0);
    CHECK(test.gate.surface(facts(1920, 1920)) == motchi::host::SurfaceResult::Published);
    CHECK(test.runtime.lastSurface.client_width == 1920);
}

void nestedAndResizeStorm() {
    Fixture test;
    CHECK(test.gate.surface(facts()) == motchi::host::SurfaceResult::Published);

    test.runtime.nestedFacts = facts(1600, 1600);
    test.runtime.sendNestedEvents = true;
    CHECK(test.gate.frame(10));
    CHECK(test.runtime.frames == 1 && test.gate.droppedFrames() == 1);
    CHECK(test.runtime.surfaces == 2 && test.runtime.lastSurface.client_width == 1600);

    const uint32_t before = test.runtime.surfaces;
    {
        auto worldOpen = test.gate.blockingOperation();
        (void)worldOpen;
        CHECK(!test.gate.frame(20));
        for (uint32_t width = 1700; width < 1800; ++width)
            CHECK(test.gate.surface(facts(width, width)) == motchi::host::SurfaceResult::Deferred);
        CHECK(!test.gate.frame(21));
        CHECK(test.runtime.surfaces == before);
    }
    CHECK(test.runtime.surfaces == before + 1);
    CHECK(test.runtime.lastSurface.client_width == 1799);
    CHECK(test.gate.droppedFrames() == 3);

    auto replaced = facts(1799, 1799);
    ++replaced.window;
    const uint32_t beforeReplacement = test.runtime.surfaces;
    {
        auto dispatchBlocked = test.gate.blockingOperation();
        (void)dispatchBlocked;
        CHECK(test.gate.surface(replaced) == motchi::host::SurfaceResult::Deferred);
    }
    CHECK(test.gate.surfaces().lastResult() == motchi::host::SurfaceResult::RestartRequired);
    CHECK(test.runtime.surfaces == beforeReplacement);
}

void teardownRules() {
    Fixture test;
    motchi::host::TeardownGate teardown(test.session);
    CHECK(!teardown.windowDestroyPermitted() && !teardown.unloadPermitted());
    teardown.requestStop();
    CHECK(test.runtime.stops == 1 && test.runtime.destroys == 0 && test.window.closes == 0);
    CHECK(!teardown.windowDestroyPermitted() && !teardown.unloadPermitted());
    test.runtime.stopResult = MOTCHI_RT_OK;
    teardown.pump();
    CHECK(test.session.state() == MOTCHI_RT_STATE_STOPPED);
    CHECK(test.runtime.destroys == 1 && test.window.closes == 1);
    CHECK(teardown.windowDestroyPermitted() && teardown.unloadPermitted());
}

void quarantineRules() {
    Fixture test;
    motchi::host::TeardownGate teardown(test.session);
    teardown.requestStop();
    test.runtime.stopResult = MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    teardown.pump();
    CHECK(test.session.state() == MOTCHI_RT_STATE_QUARANTINED);
    CHECK(test.runtime.destroys == 0 && test.window.closes == 0);
    CHECK(!teardown.windowDestroyPermitted() && !teardown.unloadPermitted());
    test.runtime.stopResult = MOTCHI_RT_OK;
    teardown.pump();
    CHECK(teardown.windowDestroyPermitted() && teardown.unloadPermitted());
    CHECK(test.runtime.destroys == 1 && test.window.closes == 1);
}
}  // namespace

int main() {
    surfaceRules();
    nestedAndResizeStorm();
    teardownRules();
    quarantineRules();
    std::puts("PASS host_gate");
    return 0;
}
