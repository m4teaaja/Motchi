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
using motchi::host::SurfaceResult;
constexpr uint64_t kWindow = 71;

void check(bool value, const char* expression, int line) {
    if (!value) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
        std::exit(1);
    }
}
#define CHECK(value) check((value), #value, __LINE__)

// Records every window-port call in order.
struct Window final : motchi::host::WindowPort {
    bool acquireCapture() noexcept override { calls.push_back("acquire"); if (onAcquire) { const auto run = onAcquire; run(); } return true; }
    void restoreCapture() noexcept override { calls.push_back("restore"); if (onRestore) { const auto run = onRestore; run(); } }
    void closeWindow() noexcept override { calls.push_back("window-close"); if (onClose) { const auto run = onClose; run(); } }
    void wakeDispatch() noexcept override { calls.push_back("wake"); }
    std::vector<std::string> calls;
    std::function<void()> onRestore;
    std::function<void()> onAcquire;
    std::function<void()> onClose;
};

// Scripted runtime behind the real Session. Every Session-visible call is recorded in order.
struct Runtime {
    static inline Runtime* current = nullptr;
    const motchi_rt_host_v1* host = nullptr;
    FrameGate* gate = nullptr;
    std::vector<std::string> calls;
    uint64_t generation = 0;
    uint64_t surfaceGeneration = 0;
    uint32_t stopState = MOTCHI_RT_STATE_STOPPING;
    bool alive = false;
    bool failQuery = false;
    bool closeInSurface = false;
    std::function<void()> duringSurface;
    std::function<void()> duringFrame;
    std::function<void()> duringInput;

    static motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info, motchi_rt_query_result* out) {
        auto& self = *current;
        self.calls.push_back("query");
        if (self.failQuery) return MOTCHI_RT_E_INVALID_ARGUMENT;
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
        if (self.duringSurface) { const auto run = self.duringSurface; run(); }
        if (std::exchange(self.closeInSurface, false)) self.gate->close();
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL frame(motchi_rt_instance* instance, uint64_t surface) {
        auto& self = get(instance);
        CHECK(surface == self.surfaceGeneration);
        self.calls.push_back("frame");
        if (self.duringFrame) { const auto run = self.duringFrame; run(); }
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL input(motchi_rt_instance* instance, const motchi_rt_input_batch* batch) {
        auto& self = get(instance);
        self.calls.push_back(batch->events[0].kind == MOTCHI_RT_INPUT_CANCEL ? "input:cancel" : "input");
        if (self.duringInput) { const auto run = self.duringInput; run(); }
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
        return MOTCHI_RT_OK;
    }
    static motchi_rt_status MOTCHI_RT_CALL poll(motchi_rt_instance*, motchi_rt_stop_status* out) {
        current->calls.push_back("poll");
        *out = {sizeof(*out), current->stopState,
                current->stopState == MOTCHI_RT_STATE_STOPPED ? MOTCHI_RT_OK : MOTCHI_RT_PENDING, 0, 0};
        return out->result;
    }
    static motchi_rt_status MOTCHI_RT_CALL destroy(motchi_rt_instance* instance) {
        auto& self = get(instance);
        self.calls.push_back("destroy");
        self.alive = false;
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
        window.calls.clear();
    }
    // Publishes a focused surface and holds capture, leaving both logs empty.
    void holdCapture() {
        start();
        CHECK(gate.surface(facts()) == SurfaceResult::Published);
        runtime.host->capture_intent(runtime.host->context, 0, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
        gate.pump();
        window.calls.clear();
        runtime.calls.clear();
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

    static SurfaceFacts facts(uint32_t width = 1920, bool focused = true, bool visible = true,
                              bool minimized = false) {
        return {kWindow, width, 1080, width, 1080, 96, 96, focused, visible, minimized};
    }
};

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

// Point 1: the gate owns Session; only its construction-bound window can start or publish.
void ownershipAndHandle() {
    static_assert(!std::is_constructible_v<FrameGate, motchi::host::Session&, uint64_t>);
    static_assert(!std::is_copy_constructible_v<FrameGate> && !std::is_move_constructible_v<FrameGate>);
    static_assert(!std::is_default_constructible_v<FrameGate::BlockingScope>);
    static_assert(!std::is_constructible_v<FrameGate::BlockingScope, FrameGate&>);
    Fixture f;
    CHECK(f.gate.start("root", 1000) == MOTCHI_RT_PENDING);
    auto other = Fixture::facts();
    ++other.window;
    CHECK(f.gate.surface(other) == SurfaceResult::RestartRequired);
    exact(f.runtime.calls, {"query", "create", "initialize"});
}

// Point 1: input and cancel always reach Session, also inside a blocking scope.
void inputAndCancelForwarded() {
    Fixture f; f.start(); f.runtime.calls.clear();
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_KEY; event.code = 65; event.value = 1;
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.input(event) == MOTCHI_RT_DISPOSITION_CONSUMED);
        f.gate.cancel();
    }
    exact(f.runtime.calls, {"input", "input:cancel", "capture"});
}

// Point 2: busy means an open blocking scope; frames drop and facts wait for the newest.
void busyDefersAndDropsFrames() {
    Fixture f; f.start(); f.runtime.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        CHECK(!f.gate.frame(1));
        CHECK(f.gate.surface(Fixture::facts(1400)) == SurfaceResult::Deferred);
        CHECK(f.gate.surface(Fixture::facts(16385)) == SurfaceResult::Rejected);
        CHECK(f.runtime.calls.empty());
        CHECK(f.gate.droppedFrames() == 1);
    }
    exact(f.runtime.calls, {"surface:1400:3"});
    CHECK(f.gate.frame(2));
    exact(f.runtime.calls, {"surface:1400:3", "frame"});
}

// Point 3 and requirement: focus lost and regained inside one blocking scope while capture is held.
void lostAndRegainedInOneScope() {
    Fixture f; f.holdCapture();
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.surface(Fixture::facts(1400, false)) == SurfaceResult::Deferred);
        // The loss is cancelled at once and capture is released, before any delivery.
        exact(f.runtime.calls, {"input:cancel", "capture"});
        exact(f.window.calls, {"restore"});
        CHECK(f.gate.surface(Fixture::facts(1500)) == SurfaceResult::Deferred);
        exact(f.runtime.calls, {"input:cancel", "capture"});
    }
    // Only the newest regained fact is delivered; Session never saw the loss, so no second cancel.
    exact(f.runtime.calls, {"input:cancel", "capture", "surface:1500:3"});
    exact(f.window.calls, {"restore"});
}

// Point 3: a 0x0 framebuffer is unknown, not lost; only the newest fact is kept.
void unknownFramebufferIsNotLoss() {
    Fixture f; f.holdCapture();
    SurfaceFacts unknown = Fixture::facts(1400);
    unknown.framebufferWidth = 0;
    unknown.framebufferHeight = 0;
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.surface(unknown) == SurfaceResult::Deferred);
        CHECK(f.runtime.calls.empty());
        CHECK(f.window.calls.empty());
        CHECK(f.gate.surface(Fixture::facts(1600)) == SurfaceResult::Deferred);
    }
    exact(f.runtime.calls, {"surface:1600:3"});
    exact(f.window.calls, {});
}

// Point 4: a blocking scope opened from a window callback during the delivery holds the gate.
void scopeOpenedInCallbackDuringDelivery() {
    Fixture f; f.holdCapture();
    std::optional<FrameGate::BlockingScope> callbackBlock;
    f.window.onRestore = [&] { callbackBlock.emplace(f.gate.blockingScope()); };
    CHECK(f.gate.surface(Fixture::facts(1400, false)) == SurfaceResult::Published);
    exact(f.runtime.calls, {"surface:1400:2", "input:cancel", "capture"});
    exact(f.window.calls, {"restore"});
    CHECK(f.gate.surface(Fixture::facts(1500)) == SurfaceResult::Deferred);
    CHECK(!f.gate.frame(3));
    exact(f.runtime.calls, {"surface:1400:2", "input:cancel", "capture"});
    f.window.onRestore = {};
    callbackBlock.reset();
    exact(f.runtime.calls, {"surface:1400:2", "input:cancel", "capture", "surface:1500:3"});
    CHECK(f.gate.frame(4));
    exact(f.runtime.calls, {"surface:1400:2", "input:cancel", "capture", "surface:1500:3", "frame"});
}

// Point 4: facts that arrive during delivery wait for a posted wake, never run synchronously.
void wakeIsPostedAfterDelivery() {
    Fixture f; f.start(); f.runtime.calls.clear();
    bool armed = true;
    f.runtime.duringSurface = [&] {
        if (!armed) return;
        armed = false;
        CHECK(f.gate.surface(Fixture::facts(1200)) == SurfaceResult::Deferred);
    };
    CHECK(f.gate.surface(Fixture::facts(1100)) == SurfaceResult::Published);
    exact(f.runtime.calls, {"surface:1100:3"});
    exact(f.window.calls, {"wake"});
    // Point 5: while the newer fact is pending and the wake is unconsumed, frames are dropped.
    CHECK(!f.gate.frame(1));
    exact(f.runtime.calls, {"surface:1100:3"});
    f.window.calls.clear();
    f.gate.pump();
    exact(f.runtime.calls, {"surface:1100:3", "surface:1200:3"});
    exact(f.window.calls, {});
    CHECK(f.gate.frame(2));
}

// Requirement: a wake consumed by pump() under a blocking scope delivers nothing until the scope ends.
void wakeConsumedUnderBlockingScope() {
    Fixture f; f.start(); f.runtime.calls.clear();
    bool armed = true;
    f.runtime.duringSurface = [&] {
        if (!armed) return;
        armed = false;
        CHECK(f.gate.surface(Fixture::facts(1200)) == SurfaceResult::Deferred);
    };
    CHECK(f.gate.surface(Fixture::facts(1100)) == SurfaceResult::Published);
    exact(f.window.calls, {"wake"});
    f.window.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        f.gate.pump();
        exact(f.runtime.calls, {"surface:1100:3"});
    }
    exact(f.runtime.calls, {"surface:1100:3", "surface:1200:3"});
    exact(f.window.calls, {});
}

// Point 5 and requirement: close inside a blocking scope latches, drops frames and facts, then executes.
void closeLatchedInBlockingScope() {
    Fixture f; f.start(); f.runtime.calls.clear();
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.surface(Fixture::facts(1200)) == SurfaceResult::Deferred);
        f.gate.close();
        CHECK(!f.gate.frame(1));
        CHECK(f.gate.surface(Fixture::facts(1300)) == SurfaceResult::Rejected);
        CHECK(f.runtime.calls.empty());
    }
    // The pending fact is dropped with the close; no surface is sent.
    exact(f.runtime.calls, {"stop", "poll", "poll"});
    CHECK(!f.gate.teardownPermitted());
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.pump();
    exact(f.runtime.calls, {"stop", "poll", "poll", "poll", "destroy"});
    CHECK(f.gate.teardownPermitted() && f.gate.unloadPermitted());
}

// Requirement: close requested inside a Session call runs once that call has returned.
void closeRequestedInsideSessionCall() {
    Fixture f; f.start(); f.runtime.calls.clear();
    f.runtime.closeInSurface = true;
    CHECK(f.gate.surface(Fixture::facts(1300)) == SurfaceResult::Published);
    // Close has priority at idle: the stop request follows the delivery in the same settle.
    exact(f.runtime.calls, {"surface:1300:3", "stop", "poll", "poll"});
    exact(f.window.calls, {});
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.pump();
    exact(f.runtime.calls, {"surface:1300:3", "stop", "poll", "poll", "poll", "destroy"});
    CHECK(f.gate.teardownPermitted());
    exact(f.window.calls, {"window-close"});
}
// Point 6: teardown is refused while a gate call is on the stack, even when Session reports stopped.
void teardownRefusedDuringStartFailure() {
    Fixture f;
    CHECK(!f.gate.teardownPermitted());
    f.runtime.failQuery = true;
    bool seenDuringClose = true;
    int closeCalls = 0;
    f.window.onClose = [&] { ++closeCalls; seenDuringClose = f.gate.teardownPermitted(); };
    CHECK(f.gate.start("root", 1000) == MOTCHI_RT_E_INVALID_ARGUMENT);
    CHECK(closeCalls == 1);
    CHECK(!seenDuringClose);
    exact(f.window.calls, {"window-close"});
    CHECK(f.gate.teardownPermitted());
}

// Requirement: start failing at query followed by close, then restart with no pending facts crossing.
void startFailureCloseAndRestart() {
    Fixture f;
    f.runtime.failQuery = true;
    CHECK(f.gate.start("root", 1000) == MOTCHI_RT_E_INVALID_ARGUMENT);
    exact(f.runtime.calls, {"query"});
    f.gate.close();
    exact(f.runtime.calls, {"query"});
    exact(f.window.calls, {"window-close"});
    CHECK(f.gate.teardownPermitted());

    f.runtime.failQuery = false;
    f.runtime.calls.clear();
    CHECK(f.gate.start("restart", 1) == MOTCHI_RT_PENDING);
    f.runtime.ready();
    f.gate.pump();
    exact(f.runtime.calls, {"query", "create", "initialize"});
    CHECK(f.gate.state() == MOTCHI_RT_STATE_READY);
}

// Requirement: rejected start changes nothing; a restart drops facts that were pending at close.
void rejectedStartAndRestart() {
    Fixture f; f.start(); f.runtime.calls.clear();
    CHECK(f.gate.start("wrong-state", 1) == MOTCHI_RT_E_WRONG_STATE);
    exact(f.runtime.calls, {});
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.start("busy", 1) == MOTCHI_RT_E_REENTRANT);
        CHECK(f.gate.surface(Fixture::facts(1700)) == SurfaceResult::Deferred);
        f.gate.close();
    }
    exact(f.runtime.calls, {"stop", "poll", "poll"});
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.gate.pump();
    CHECK(f.gate.teardownPermitted());
    f.runtime.calls.clear();
    CHECK(f.gate.start("restart", 1) == MOTCHI_RT_PENDING);
    exact(f.runtime.calls, {"query", "create", "initialize"});
    f.runtime.ready();
    f.gate.pump();
    CHECK(f.gate.surface(Fixture::facts(1800)) == SurfaceResult::Published);
    exact(f.runtime.calls, {"query", "create", "initialize", "surface:1800:3"});
}

// Point 7: retained input pairing belongs to Session and follows CE-10, also after close.
void retainedPairingSurvivesClose() {
    Fixture f; f.start(); f.runtime.calls.clear();
    motchi_rt_input_event make{};
    make.kind = MOTCHI_RT_INPUT_KEY; make.code = 30; make.value = 1;
    CHECK(f.gate.input(make) == MOTCHI_RT_DISPOSITION_CONSUMED);
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.runtime.calls.clear();
    f.gate.close();
    exact(f.runtime.calls, {"stop", "poll", "destroy"});
    motchi_rt_input_event brk = make;
    brk.value = 0;
    CHECK(f.gate.input(brk) == MOTCHI_RT_DISPOSITION_CONSUMED);
    exact(f.runtime.calls, {"stop", "poll", "destroy"});
}
// A wake consumed under a scope with nothing pending is replayed by the scope's end.
void consumedWakeWithNothingPending() {
    Fixture f;
    CHECK(f.gate.start("root", 1000) == MOTCHI_RT_PENDING);
    {
        auto blocked = f.gate.blockingScope();
        f.runtime.ready();
        f.gate.pump();
        CHECK(f.gate.state() != MOTCHI_RT_STATE_READY);
    }
    CHECK(f.gate.state() == MOTCHI_RT_STATE_READY);
}

// An input call between a delivery and its posted wake must not deliver the waiting fact.
void inputDoesNotDeliverBeforeWake() {
    Fixture f; f.start(); f.runtime.calls.clear();
    bool armed = true;
    f.runtime.duringSurface = [&] {
        if (!armed) return;
        armed = false;
        CHECK(f.gate.surface(Fixture::facts(1200)) == SurfaceResult::Deferred);
    };
    CHECK(f.gate.surface(Fixture::facts(1100)) == SurfaceResult::Published);
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_KEY; event.code = 65; event.value = 1;
    (void)f.gate.input(event);
    f.gate.cancel();
    exact(f.runtime.calls, {"surface:1100:3", "input", "input:cancel", "capture"});
    exact(f.window.calls, {"wake"});
    f.gate.pump();
    exact(f.runtime.calls, {"surface:1100:3", "input", "input:cancel", "capture", "surface:1200:3"});
}

// Close requested by a capture restore during a delivery runs before the trailing pump returns.
void closeDuringDeliveryHasPriority() {
    Fixture f; f.holdCapture();
    f.runtime.stopState = MOTCHI_RT_STATE_STOPPED;
    f.window.onRestore = [&] { f.window.onRestore = {}; f.gate.close(); };
    CHECK(f.gate.surface(Fixture::facts(1400, false)) == SurfaceResult::Published);
    CHECK(f.gate.teardownPermitted());
    exact(f.window.calls, {"restore", "window-close"});
}

// A loss reported after close was latched still releases capture at once.
void lossAfterLatchedCloseReleasesCapture() {
    Fixture f; f.holdCapture();
    auto blocked = f.gate.blockingScope();
    f.gate.close();
    CHECK(f.gate.surface(Fixture::facts(1400, false)) == SurfaceResult::Rejected);
    exact(f.window.calls, {"restore"});
}

// The caller gets the result of its own facts, not of facts queued during the trailing pump.
void surfaceReturnsItsOwnResult() {
    Fixture f; f.start();
    CHECK(f.gate.surface(Fixture::facts(1100)) == SurfaceResult::Published);
    f.window.onAcquire = [&] {
        f.window.onAcquire = {};
        CHECK(f.gate.surface(Fixture::facts(1300)) == SurfaceResult::Deferred);
    };
    // The intent is applied by the pump that follows the delivery of 1200.
    f.runtime.host->capture_intent(f.runtime.host->context, 0, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
    CHECK(f.gate.surface(Fixture::facts(1200)) == SurfaceResult::Published);
    CHECK(!f.window.onAcquire);
}
// A newer fact reported from the cancel callback must not be overwritten by the older loss.
void newerFactFromCancelWins() {
    Fixture f; f.holdCapture();
    f.window.onRestore = [&] {
        f.window.onRestore = {};
        CHECK(f.gate.surface(Fixture::facts(1500)) == SurfaceResult::Deferred);
    };
    {
        auto blocked = f.gate.blockingScope();
        CHECK(f.gate.surface(Fixture::facts(1400, false)) == SurfaceResult::Deferred);
    }
    exact(f.runtime.calls, {"input:cancel", "capture", "surface:1500:3"});
}

// A wake consumed while a Session call is on the stack is posted again when the call returns.
void busyPumpWakeIsReplayed() {
    Fixture f; f.start();
    CHECK(f.gate.surface(Fixture::facts(1100)) == SurfaceResult::Published);
    size_t posted = 0;
    f.runtime.duringInput = [&] {
        f.runtime.duringInput = {};
        f.runtime.host->capture_intent(f.runtime.host->context, 0, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
        f.gate.pump();
        posted = f.window.calls.size();
    };
    motchi_rt_input_event event{};
    event.kind = MOTCHI_RT_INPUT_KEY; event.code = 65; event.value = 1;
    (void)f.gate.input(event);
    CHECK(f.window.calls.size() == posted + 1 && f.window.calls.back() == "wake");
    f.gate.pump();
    CHECK(f.window.calls.back() == "acquire");
}
}  // namespace

int main() {
    newerFactFromCancelWins();
    busyPumpWakeIsReplayed();
    consumedWakeWithNothingPending();
    inputDoesNotDeliverBeforeWake();
    closeDuringDeliveryHasPriority();
    lossAfterLatchedCloseReleasesCapture();
    surfaceReturnsItsOwnResult();
    ownershipAndHandle();
    inputAndCancelForwarded();
    busyDefersAndDropsFrames();
    lostAndRegainedInOneScope();
    unknownFramebufferIsNotLoss();
    scopeOpenedInCallbackDuringDelivery();
    wakeIsPostedAfterDelivery();
    wakeConsumedUnderBlockingScope();
    closeLatchedInBlockingScope();
    closeRequestedInsideSessionCall();
    teardownRefusedDuringStartFailure();
    startFailureCloseAndRestart();
    rejectedStartAndRestart();
    retainedPairingSurvivesClose();
    std::puts("PASS host_gate");
    return 0;
}
