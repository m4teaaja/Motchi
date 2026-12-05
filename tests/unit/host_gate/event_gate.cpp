// Copyright (c) 2026 The Motchi authors. MIT License.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "motchi/host/event_gate.h"
#include "motchi/runtime_v1_reference.h"

namespace {
using motchi::host::FrameGate;
using motchi::host::SurfaceFacts;
constexpr uint64_t kWindow = 71;

void check(bool value, const char* expression, int line) {
    if (!value) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
        std::exit(1);
    }
}
#define CHECK(value) check((value), #value, __LINE__)

struct Window final : motchi::host::WindowPort {
    bool acquireCapture() noexcept override { calls.push_back("acquire"); return true; }
    void restoreCapture() noexcept override { calls.push_back("restore"); if (onRestore) onRestore(); }
    void closeWindow() noexcept override { calls.push_back("window-close"); }
    void wakeDispatch() noexcept override { calls.push_back("wake"); }
    std::vector<std::string> calls;
    std::function<void()> onRestore;
};

struct Runtime {
    static inline Runtime* current = nullptr;
    const motchi_rt_host_v1* host = nullptr;
    FrameGate* gate = nullptr;
    std::vector<std::string> calls;
    uint64_t generation = 0;
    uint64_t surfaceGeneration = 0;
    uint32_t state = MOTCHI_RT_STATE_STOPPED;
    uint32_t stopState = MOTCHI_RT_STATE_STOPPING;
    bool alive = false;
    bool closeInSurface = false;
    std::function<void()> duringSurface;
    std::function<void()> duringFrame;

    static motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info, motchi_rt_query_result* out) {
        auto& self = *current;
        self.calls.push_back("query");
        motchi_rt_negotiated negotiated{};
        auto status = motchi_rt_negotiate_v1(info->host, &api, &negotiated);
        return status == MOTCHI_RT_OK ? motchi_rt_write_query_result(out, &negotiated) : status;
    }
    static motchi_rt_status MOTCHI_RT_CALL create(const motchi_rt_create_info* info, motchi_rt_instance** out) {
        auto& self = *current;
        self.calls.push_back("create");
        self.host = info->host;
        self.surfaceGeneration = 0;
        self.alive = true;
        self.state = MOTCHI_RT_STATE_INITIALIZING;
        *out = reinterpret_cast<motchi_rt_instance*>(&self);
        return MOTCHI_RT_OK;
    }
    static Runtime& get(motchi_rt_instance* instance) {
        auto& self = *reinterpret_cast<Runtime*>(instance);
        CHECK(self.alive);
        return self;
    }
    static motchi_rt_status MOTCHI_RT_CALL initialize(motchi_rt_instance*, const motchi_rt_init_info* info) {
        current->calls.push_back("initialize");
        current->generation = info->instance_generation;
        return MOTCHI_RT_PENDING;
    }
    static motchi_rt_status MOTCHI_RT_CALL surface(motchi_rt_instance* instance, const motchi_rt_surface_info* info) {
        auto& self = get(instance);
        CHECK(motchi_rt_validate_surface(info, kWindow, self.surfaceGeneration) == MOTCHI_RT_OK);
        self.surfaceGeneration = info->generation;
        self.calls.push_back("surface:" + std::to_string(info->client_width) + ":" +
                             std::to_string(info->flags));
        if (self.duringSurface) self.duringSurface();
        if (std::exchange(self.closeInSurface, false)) self.gate->close();
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL frame(motchi_rt_instance* instance, uint64_t surface) {
        auto& self = get(instance);
        CHECK(surface == self.surfaceGeneration);
        self.calls.push_back("frame");
        if (self.duringFrame) self.duringFrame();
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL input(motchi_rt_instance* instance, const motchi_rt_input_batch* batch) {
        get(instance).calls.push_back(batch->events[0].kind == MOTCHI_RT_INPUT_CANCEL ? "input:cancel" : "input");
        batch->dispositions[0] = MOTCHI_RT_DISPOSITION_CONSUMED;
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL capture(motchi_rt_instance*, const motchi_rt_capture_info*) {
        current->calls.push_back("capture");
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL sample(motchi_rt_instance*, const motchi_rt_frame_sample*) {
        current->calls.push_back("sample");
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL stop(motchi_rt_instance*, uint32_t) {
        current->calls.push_back("stop");
        current->state = MOTCHI_RT_STATE_STOPPING;
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL poll(motchi_rt_instance*, motchi_rt_stop_status* out) {
        current->calls.push_back("poll");
        *out = {sizeof(*out), current->stopState, current->stopState == MOTCHI_RT_STATE_STOPPED ? MOTCHI_RT_OK : MOTCHI_RT_PENDING, 0, 0};
        return out->result;
    }
    static motchi_rt_status MOTCHI_RT_CALL destroy(motchi_rt_instance* instance) {
        auto& self = get(instance);
        self.calls.push_back("destroy");
        self.alive = false;
        self.state = MOTCHI_RT_STATE_STOPPED;
        self.host = nullptr;
        return MOTCHI_RT_OK;
    }
    void ready() { host->readiness(host->context, generation, MOTCHI_RT_OK); }
    static const motchi_rt_api_v1 api;
};

const motchi_rt_api_v1 Runtime::api{{sizeof(Runtime::api), MOTCHI_RT_ABI_MAJOR, MOTCHI_RT_ABI_MINOR, 0, 0, 0},
    Runtime::query, Runtime::create, Runtime::initialize, Runtime::surface, Runtime::frame, Runtime::input,
    Runtime::capture, Runtime::sample, Runtime::stop, Runtime::poll, Runtime::destroy};

struct Fixture {
    Fixture() : gate(Runtime::api, window, kWindow) {
        Runtime::current = &runtime;
        runtime.gate = &gate;
    }
    void start() {
        CHECK(gate.start("root", 1000) == MOTCHI_RT_PENDING);
        runtime.ready();
        gate.pump();
        CHECK(gate.state() == MOTCHI_RT_STATE_READY);
    }
    void stop() {
        runtime.stopState = MOTCHI_RT_STATE_STOPPED;
        gate.close();
        gate.pump();
    }
    ~Fixture() {
        if (runtime.alive) {
            runtime.stopState = MOTCHI_RT_STATE_STOPPED;
            gate.close();
            gate.pump();
        }
        Runtime::current = nullptr;
    }
    Runtime runtime;
    Window window;
    FrameGate gate;
};

SurfaceFacts facts(uint32_t width = 1920, bool focused = true, bool visible = true, bool minimized = false) {
    return {kWindow, width, 1080, width, 1080, 96, 96, focused, visible, minimized};
}

void exact(const std::vector<std::string>& actual, std::initializer_list<std::string> expected) {
    const std::vector<std::string> wanted(expected);
    if (actual != wanted) {
        std::fprintf(stderr, "actual:");
        for (const auto& item : actual) std::fprintf(stderr, " %s", item.c_str());
        std::fprintf(stderr, "\nexpected:");
        for (const auto& item : wanted) std::fprintf(stderr, " %s", item.c_str());
        std::fprintf(stderr, "\n");
        CHECK(actual == wanted);
    }
}

// Rule 1: the sole gate owns Session and only its construction-bound window
// can start or publish facts.
void ownershipAndHandle() {
    static_assert(!std::is_constructible_v<FrameGate, motchi::host::Session&, uint64_t>);
    static_assert(std::is_same_v<decltype(&FrameGate::start),
                                 motchi_rt_status (FrameGate::*)(std::string_view, uint32_t) noexcept>);
    Fixture f;
    CHECK(f.gate.start("root", 1000) == MOTCHI_RT_PENDING);
    auto other = facts();
    ++other.window;
    CHECK(f.gate.surface(other) == motchi::host::SurfaceResult::RestartRequired);
    exact(f.runtime.calls, {"query", "create", "initialize"});
}

// Rule 8: neither the owning gate nor any exposed companion can be copied to
// create another Session path.
void noOwnershipEscape() {
    static_assert(!std::is_copy_constructible_v<FrameGate> && !std::is_move_constructible_v<FrameGate>);
    static_assert(!std::is_default_constructible_v<FrameGate::BlockingScope>);
    static_assert(!std::is_constructible_v<FrameGate::BlockingScope, FrameGate&>);
    CHECK(true);
}

// Rule 2: busy is true for both the explicit scope and a Session dispatch.
void busyAndFrames() {
    Fixture f; f.start(); f.runtime.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        CHECK(!f.gate.frame(1));
        CHECK(f.gate.surface(facts(1400)) == motchi::host::SurfaceResult::Deferred);
        CHECK(f.gate.surface(facts(16385)) == motchi::host::SurfaceResult::Rejected);
        CHECK(f.runtime.calls.empty());
    }
    CHECK(f.gate.frame(2));
    exact(f.runtime.calls, {"surface:1400:3", "frame"});
}

// Rule 3: frames wait behind pending facts, and a flush that opens a blocking
// scope cannot sneak the waiting frame through.
void frameAfterFlushRechecksBusy() {
    Fixture f; f.start();
    CHECK(f.gate.surface(facts()) == motchi::host::SurfaceResult::Published);
    f.runtime.host->capture_intent(f.runtime.host->context, 0, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
    f.gate.pump();
    f.runtime.calls.clear(); f.window.calls.clear();
    std::optional<FrameGate::BlockingScope> callbackBlock;
    f.window.onRestore = [&] { callbackBlock.emplace(f.gate.blockingScope()); };
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.surface(facts(1500, false)) == motchi::host::SurfaceResult::Deferred);
        CHECK(f.gate.surface(facts(1600)) == motchi::host::SurfaceResult::Deferred);
    }
    CHECK(!f.gate.frame(3));
    exact(f.runtime.calls, {"surface:1600:2", "input:cancel", "capture"});
    exact(f.window.calls, {"restore"});
    callbackBlock.reset();
    f.window.onRestore = {};
    CHECK(f.gate.frame(4));
    exact(f.runtime.calls, {"surface:1600:2", "input:cancel", "capture", "surface:1600:3", "frame"});
}

// Rule 4: newest valid state wins, but an intermediate loss is delivered so
// Session cancels input and restores capture before the regained state.
void lostAndRegainedWhileCaptured() {
    Fixture f; f.start();
    CHECK(f.gate.surface(facts()) == motchi::host::SurfaceResult::Published);
    f.runtime.host->capture_intent(f.runtime.host->context, 0, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
    f.gate.pump();
    f.runtime.calls.clear(); f.window.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        auto lost = facts(1400, false, true);
        CHECK(f.gate.surface(lost) == motchi::host::SurfaceResult::Deferred);
        CHECK(f.gate.surface(facts(1500)) == motchi::host::SurfaceResult::Deferred);
    }
    exact(f.runtime.calls, {"surface:1500:2", "input:cancel", "capture", "surface:1500:3"});
    exact(f.window.calls, {"restore"});
}

// Rule 4 bound: at most two dispatches per gate call; remaining latest facts
// wake the host dispatcher.
void boundedFlushAndWindowReentry() {
    Fixture f; f.start(); f.runtime.calls.clear();
    uint32_t next = 1100;
    f.runtime.duringFrame = [&] {
        CHECK(f.gate.surface(facts(next)) == motchi::host::SurfaceResult::Deferred);
        next += 100;
    };
    f.runtime.duringSurface = [&] {
        if (next <= 1300) {
            CHECK(f.gate.surface(facts(next)) == motchi::host::SurfaceResult::Deferred);
            next += 100;
        }
    };
    CHECK(f.gate.frame(1));
    exact(f.runtime.calls, {"frame", "surface:1100:3", "surface:1200:3"});
    CHECK(!f.window.calls.empty() && f.window.calls.back() == "wake");
    f.runtime.duringFrame = {};
    f.gate.pump();
    exact(f.runtime.calls, {"frame", "surface:1100:3", "surface:1200:3", "surface:1300:3"});
}

// Rule 5: close latches through a blocking scope and through a Session call;
// no later surface/frame is sent, and destroy is required for permission.
void latchedClose() {
    Fixture f; f.start(); f.runtime.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        f.gate.close();
        CHECK(!f.gate.frame(1));
        CHECK(f.gate.surface(facts(1200)) == motchi::host::SurfaceResult::Deferred);
        CHECK(f.runtime.calls.empty());
    }
    exact(f.runtime.calls, {"stop", "poll"});
    CHECK(!f.gate.teardownPermitted());
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.pump();
    exact(f.runtime.calls, {"stop", "poll", "poll", "destroy"});
    CHECK(f.gate.teardownPermitted() && f.gate.unloadPermitted());

    Fixture inside; inside.start(); inside.runtime.calls.clear();
    inside.runtime.closeInSurface = true;
    CHECK(inside.gate.surface(facts(1300)) == motchi::host::SurfaceResult::Published);
    exact(inside.runtime.calls, {"surface:1300:3", "stop", "poll"});
}

// Rule 6: input and cancel reach Session during a blocking scope, and input
// after close is passed through rather than trapped by the gate.
void inputAndCancel() {
    Fixture f; f.start(); f.runtime.calls.clear();
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_KEY; event.code = 65; event.value = 1;
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.input(event) == MOTCHI_RT_DISPOSITION_CONSUMED);
        f.gate.cancel();
    }
    exact(f.runtime.calls, {"input", "input:cancel", "capture"});
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.close(); f.gate.pump();
    const auto before = f.runtime.calls.size();
    CHECK(f.gate.input(event) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(f.runtime.calls.size() == before);
}

// Rule 7: failed starts have no side effects; accepted restart discards pending
// facts from the previous lifetime.
void rejectedStartAndRestart() {
    Fixture f; f.start(); f.runtime.calls.clear();
    CHECK(f.gate.start("wrong-state", 1) == MOTCHI_RT_E_WRONG_STATE);
    exact(f.runtime.calls, {});
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.start("busy", 1) == MOTCHI_RT_E_REENTRANT);
        CHECK(f.gate.surface(facts(1700)) == motchi::host::SurfaceResult::Deferred);
    }
    exact(f.runtime.calls, {"surface:1700:3"});
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.close(); f.gate.pump();
    CHECK(f.gate.start("restart", 1) == MOTCHI_RT_PENDING);
    f.runtime.ready(); f.gate.pump();
    CHECK(f.runtime.calls.size() >= 7);
    CHECK(f.runtime.calls[f.runtime.calls.size() - 3] == "query");
    CHECK(f.runtime.calls[f.runtime.calls.size() - 2] == "create");
    CHECK(f.runtime.calls.back() == "initialize");
    CHECK(f.gate.surface(facts(1800)) == motchi::host::SurfaceResult::Published);
    CHECK(f.runtime.calls.back() == "surface:1800:3");
}
}  // namespace

int main() {
    ownershipAndHandle();
    noOwnershipEscape();
    busyAndFrames();
    frameAfterFlushRechecksBusy();
    lostAndRegainedWhileCaptured();
    boundedFlushAndWindowReentry();
    latchedClose();
    inputAndCancel();
    rejectedStartAndRestart();
    std::puts("PASS host_gate");
    return 0;
}
