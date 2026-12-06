// Copyright (c) 2026 The Motchi authors. MIT License.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>

#include "motchi/host/session.h"
#include "motchi/host/desktop.h"
#include "motchi/host/settings_checkpoint.h"
#include "motchi/config/persistence.h"
#include "motchi/model/frame_sample.h"
#include "motchi/platform/unique_handle.h"
#include "motchi/runtime_v1_reference.h"

namespace {
void require(bool ok, const char* expression, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
        std::exit(1);
    }
}

#define CHECK(x) require((x), #x, __LINE__)

struct Runtime {
    const motchi_rt_host_v1* host = nullptr;
    uint64_t generation = 0;
    uint64_t surface = 0;
    uint32_t epoch = 0;
    uint32_t frames = 0;
    uint32_t cancels = 0;
    uint32_t stops = 0;
    uint32_t destroys = 0;
    uint32_t readyCalls = 0;
    uint32_t breaks = 0;
    uint32_t mouseBreaks = 0;
    float mouseBreakX = 0, mouseBreakY = 0;
    uint32_t breakEpoch = 0;
    uint32_t escapeMakes = 0;
    bool escapeCloses = false;
    uint8_t disposition = MOTCHI_RT_DISPOSITION_PASS;
    bool alive = false;
    motchi_rt_status stopResult = MOTCHI_RT_PENDING;
    std::array<motchi_rt_frame_sample, 8> samples{};
    size_t sampleCount = 0;

    static inline Runtime* current = nullptr;

    static motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info, motchi_rt_query_result* out) {
        CHECK(motchi_rt_validate_query_info(info) == MOTCHI_RT_OK);
        motchi_rt_negotiated negotiated{};
        const auto status = motchi_rt_negotiate_v1(info->host, &api, &negotiated);
        CHECK(status == MOTCHI_RT_OK);
        return motchi_rt_write_query_result(out, &negotiated);
    }

    static motchi_rt_status MOTCHI_RT_CALL create(const motchi_rt_create_info* info, motchi_rt_instance** out) {
        auto& r = *current;
        CHECK(!r.alive);
        CHECK(motchi_rt_validate_create_info(info) == MOTCHI_RT_OK);
        r.host = info->host;
        r.alive = true;
        r.surface = 0;
        r.epoch = 0;
        r.stopResult = MOTCHI_RT_PENDING;
        *out = reinterpret_cast<motchi_rt_instance*>(&r);
        return MOTCHI_RT_OK;
    }

    static Runtime& get(motchi_rt_instance* instance) {
        auto& r = *reinterpret_cast<Runtime*>(instance);
        CHECK(r.alive);
        return r;
    }

    static motchi_rt_status MOTCHI_RT_CALL initialize(motchi_rt_instance* instance, const motchi_rt_init_info* info) {
        get(instance).generation = info->instance_generation;
        return MOTCHI_RT_PENDING;
    }

    static motchi_rt_status MOTCHI_RT_CALL changeSurface(motchi_rt_instance* instance, const motchi_rt_surface_info* info) {
        auto& r = get(instance);
        CHECK(info->generation == r.surface + 1);
        r.surface = info->generation;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL frame(motchi_rt_instance* instance, uint64_t generation) {
        auto& r = get(instance);
        CHECK(r.surface == generation);
        ++r.frames;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL input(motchi_rt_instance* instance, const motchi_rt_input_batch* batch) {
        auto& r = get(instance);
        CHECK(motchi_rt_validate_input_batch(batch) == MOTCHI_RT_OK);
        CHECK(batch->event_count == 1 && batch->capture_epoch == r.epoch);
        CHECK(batch->events[0].capture_epoch == r.epoch);
        if (batch->events[0].kind == MOTCHI_RT_INPUT_CANCEL) ++r.cancels;
        const auto& event = batch->events[0];
        if (event.kind == MOTCHI_RT_INPUT_KEY && event.value == 0) {
            ++r.breaks;
            r.breakEpoch = event.capture_epoch;
        }
        if (event.kind == MOTCHI_RT_INPUT_MOUSE_BUTTON && event.value == 0) {
            ++r.mouseBreaks;
            r.mouseBreakX = event.x;
            r.mouseBreakY = event.y;
        }
        if (event.kind == MOTCHI_RT_INPUT_KEY && event.code == 1 && event.value == 1) {
            ++r.escapeMakes;
            if (r.escapeCloses) r.intent(MOTCHI_RT_CAPTURE_INTENT_RELEASE, r.epoch);
        }
        batch->dispositions[0] = r.disposition;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL capture(motchi_rt_instance* instance, const motchi_rt_capture_info* info) {
        auto& r = get(instance);
        CHECK(motchi_rt_validate_capture(info, r.epoch) == MOTCHI_RT_OK);
        r.epoch = info->capture_epoch;
        r.disposition = info->state == MOTCHI_RT_CAPTURE_RUNTIME ? MOTCHI_RT_DISPOSITION_CONSUMED :
                                                                 MOTCHI_RT_DISPOSITION_PASS;
        CHECK(((info->flags & MOTCHI_RT_CAPTURE_CURSOR_VISIBLE) != 0) == (info->state == MOTCHI_RT_CAPTURE_RUNTIME));
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL sample(motchi_rt_instance* instance, const motchi_rt_frame_sample* info) {
        auto& r = get(instance);
        CHECK(r.sampleCount < r.samples.size());
        r.samples[r.sampleCount++] = *info;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL stop(motchi_rt_instance* instance, uint32_t) {
        ++get(instance).stops;
        return MOTCHI_RT_OK;
    }

    static motchi_rt_status MOTCHI_RT_CALL poll(motchi_rt_instance* instance, motchi_rt_stop_status* out) {
        auto& r = get(instance);
        CHECK(out->struct_size == sizeof(*out));
        return r.stopResult;
    }

    static motchi_rt_status MOTCHI_RT_CALL destroy(motchi_rt_instance* instance) {
        auto& r = get(instance);
        CHECK(r.stopResult == MOTCHI_RT_OK);
        ++r.destroys;
        r.alive = false;
        r.host = nullptr;
        return MOTCHI_RT_OK;
    }

    void ready(motchi_rt_status status, uint64_t instanceGeneration = 0) {
        CHECK(alive);
        ++readyCalls;
        host->readiness(host->context, instanceGeneration ? instanceGeneration : generation, status);
    }

    void intent(uint32_t value, uint32_t fromEpoch) const {
        CHECK(alive);
        host->capture_intent(host->context, fromEpoch, value);
    }

    static const motchi_rt_api_v1 api;
};

const motchi_rt_api_v1 Runtime::api{{sizeof(Runtime::api), 1, 0, 0, 0, 0}, query, create, initialize,
    changeSurface, frame, input, capture, sample, stop, poll, destroy};

motchi_rt_surface_info facts(bool focused = true) {
    return {sizeof(motchi_rt_surface_info), MOTCHI_RT_SURFACE_VISIBLE | (focused ? MOTCHI_RT_SURFACE_FOCUSED : 0u),
            1, 0, 700, 500, 0, 0, 96, 96};
}

motchi_rt_input_event event(uint16_t kind, uint32_t code = 0, int32_t value = 0) {
    return {kind, 0, code, value, 0, 0.2f, 0.8f, 100};
}

struct Window final : motchi::host::WindowPort {
    bool acquireCapture() noexcept override {
        ++acquires;
        if (acquireInput) {
            CHECK(session->input(event(acquireKind, acquireCode, acquireValue)) == MOTCHI_RT_DISPOSITION_DROPPED);
        }
        if (nested) {
            CHECK(session->frame(100, 10) == MOTCHI_RT_E_REENTRANT);
            CHECK(session->surface(facts()) == MOTCHI_RT_E_REENTRANT);
            session->close();
        }
        return !deny;
    }
    void restoreCapture() noexcept override {
        ++restores;
        if (nestedBreak) {
            const auto release = event(MOTCHI_RT_INPUT_KEY, nestedCode, nestedValue);
            CHECK(session->input(release) == nestedDisposition);
        }
    }
    void closeWindow() noexcept override {
        CHECK(!runtime->alive);
        ++closes;
    }

    Runtime* runtime = nullptr;
    motchi::host::Session* session = nullptr;
    uint32_t acquires = 0;
    uint32_t restores = 0;
    uint32_t closes = 0;
    bool nested = false;
    bool deny = false;
    bool nestedBreak = false;
    uint32_t nestedCode = 0xe01d;
    int32_t nestedValue = 0;
    bool acquireInput = false;
    uint16_t acquireKind = MOTCHI_RT_INPUT_KEY;
    uint32_t acquireCode = 0;
    int32_t acquireValue = 0;
    uint8_t nestedDisposition = MOTCHI_RT_DISPOSITION_CONSUMED;
};

struct Fixture {
    Fixture() : session(Runtime::api, window) {
        Runtime::current = &runtime;
        window.runtime = &runtime;
        window.session = &session;
    }

    void start() {
        CHECK(session.start(1, "C:\\MotchiTest", 100) == MOTCHI_RT_PENDING);
        CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    }

    void ready() {
        runtime.ready(MOTCHI_RT_OK);
        session.pump();
        CHECK(session.state() == MOTCHI_RT_STATE_READY);
    }

    void capture() {
        runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, runtime.epoch);
        session.pump();
    }

    void finish() {
        session.close();
        runtime.stopResult = MOTCHI_RT_OK;
        session.pump();
        session.pump();
        session.close();
        CHECK(!runtime.alive && !runtime.host);
    }

    Runtime runtime;
    Window window;
    motchi::host::Session session;
};

void lifecycle() {
    Fixture test;
    for (uint32_t count = 1; count <= 25; ++count) {
        test.start();
        CHECK(test.session.start(1, "C:\\MotchiTest", 100) == MOTCHI_RT_E_WRONG_STATE);
        test.session.close();
        CHECK(test.window.closes == count - 1 && test.runtime.alive);
        test.runtime.ready(MOTCHI_RT_OK);
        test.session.pump();
        CHECK(test.session.state() == MOTCHI_RT_STATE_STOPPING);
        test.finish();
        CHECK(test.window.closes == count && test.runtime.stops == count && test.runtime.destroys == count);
    }
}

void readiness() {
    Fixture test;
    test.start();
    test.session.pump();
    CHECK(test.session.state() == MOTCHI_RT_STATE_INITIALIZING);
    CHECK(test.session.frame(100) == MOTCHI_RT_E_WRONG_STATE);
    test.runtime.ready(MOTCHI_RT_OK, test.runtime.generation + 1);
    test.session.pump();
    CHECK(test.session.state() == MOTCHI_RT_STATE_INITIALIZING);
    test.runtime.ready(MOTCHI_RT_E_DEADLINE_EXCEEDED);
    test.session.pump();
    CHECK(test.session.result() == MOTCHI_RT_E_DEADLINE_EXCEEDED);
    CHECK(test.session.state() == MOTCHI_RT_STATE_STOPPING && test.window.closes == 0);
    test.finish();
    test.start();
    test.ready();
    test.finish();
    CHECK(test.window.closes == 2 && test.runtime.destroys == 2);
}

void reentrancy() {
    Fixture test;
    test.start();
    test.ready();
    test.window.nested = true;
    test.capture();
    CHECK(test.runtime.frames == 0 && test.runtime.surface == 1);
    CHECK(test.window.acquires == 1);
    test.session.pump();
    CHECK(test.runtime.stops == 1 && test.window.restores == 1 && test.window.closes == 0);
    test.finish();
    CHECK(test.window.closes == 1);
}

void quarantine() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    test.session.close();
    test.runtime.stopResult = MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    test.session.pump();
    CHECK(test.session.state() == MOTCHI_RT_STATE_QUARANTINED);
    CHECK(!motchi_rt_unload_permitted(test.runtime.alive, 1));
    CHECK(test.window.restores == 1 && test.window.closes == 0 && test.runtime.destroys == 0);
    CHECK(test.session.start(1, "C:\\MotchiTest", 100) == MOTCHI_RT_E_BUSY);
    CHECK(test.session.frame(100) == MOTCHI_RT_E_STOPPING);
    test.runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, test.runtime.epoch);
    test.finish();
    CHECK(test.window.acquires == 1 && test.window.closes == 1 && test.runtime.destroys == 1);
    CHECK(motchi_rt_unload_permitted(test.runtime.alive, 0));
}

void input() {
    Fixture test;
    test.start();
    test.ready();
    auto& host = test.session;
    CHECK(host.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 1)) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(host.input(event(MOTCHI_RT_INPUT_TEXT, 'A')) == MOTCHI_RT_DISPOSITION_PASS);
    test.window.deny = true;
    test.capture();
    CHECK(test.runtime.epoch == 1 && test.window.acquires == 1 && test.window.restores == 0);
    test.window.deny = false;
    test.capture();
    CHECK(test.window.acquires == 2);
    CHECK(host.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(host.input(event(MOTCHI_RT_INPUT_KEY, 0xe01d, 1)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    for (uint32_t i = 1; i <= 5; ++i)
        CHECK(host.input(event(MOTCHI_RT_INPUT_MOUSE_BUTTON, i, 1)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(host.input(event(MOTCHI_RT_INPUT_WHEEL, 1, -120)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    const auto stale = test.runtime.epoch;
    CHECK(host.surface(facts(false)) == MOTCHI_RT_OK);
    CHECK(test.window.restores == 1 && test.runtime.cancels == 1);
    CHECK(host.surface(facts()) == MOTCHI_RT_OK);
    test.runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, stale);
    host.pump();
    CHECK(test.window.acquires == 2);
    // CE-10: the first break of each consumed make is consumed after CANCEL; an unmatched break passes.
    CHECK(host.input(event(MOTCHI_RT_INPUT_KEY, 0xe01d, 0)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(host.input(event(MOTCHI_RT_INPUT_KEY, 0xe01d, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    for (uint32_t i = 1; i <= 5; ++i) {
        CHECK(host.input(event(MOTCHI_RT_INPUT_MOUSE_BUTTON, i, 0)) == MOTCHI_RT_DISPOSITION_CONSUMED);
        CHECK(host.input(event(MOTCHI_RT_INPUT_MOUSE_BUTTON, i, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    }
    motchi::host::InputBuffer inbox;
    motchi::host::InputPairs ownership;
    const auto make = event(MOTCHI_RT_INPUT_KEY, 0x1e, 1);
    const auto release = event(MOTCHI_RT_INPUT_KEY, 0x1e, 0);
    CHECK(ownership.route(make, MOTCHI_RT_DISPOSITION_CONSUMED) == MOTCHI_RT_DISPOSITION_CONSUMED);
    const auto wheel = event(MOTCHI_RT_INPUT_WHEEL, 0, -120);
    for (size_t i = 0; i < MOTCHI_RT_MAX_INPUT_BATCH; ++i) CHECK(inbox.push(wheel));
    CHECK(inbox.events()[0].x == 0.2f && inbox.events()[0].y == 0.8f);
    CHECK(!inbox.push(wheel) && inbox.cancelled() && inbox.events().empty());
    CHECK(ownership.route(release, MOTCHI_RT_DISPOSITION_DROPPED) == MOTCHI_RT_DISPOSITION_CONSUMED);
    // CE-10: a consumed make keeps its repeat and break consumed across an epoch change.
    auto atEpoch = [](motchi_rt_input_event e, uint32_t epoch) {
        e.capture_epoch = epoch;
        return e;
    };
    const auto repeatEvent = event(MOTCHI_RT_INPUT_KEY, 0x1e, 2);
    CHECK(ownership.route(atEpoch(make, 1), MOTCHI_RT_DISPOSITION_CONSUMED) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(ownership.route(atEpoch(repeatEvent, 2), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(ownership.route(atEpoch(release, 2), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(ownership.route(atEpoch(release, 2), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    // A make passed to the game keeps its repeat and break across an epoch change.
    CHECK(ownership.route(atEpoch(make, 3), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(ownership.route(atEpoch(repeatEvent, 4), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(ownership.route(atEpoch(release, 5), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    // A fresh make replaces a consumed slot.
    CHECK(ownership.route(atEpoch(make, 6), MOTCHI_RT_DISPOSITION_CONSUMED) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(ownership.route(atEpoch(make, 7), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(ownership.route(atEpoch(release, 8), MOTCHI_RT_DISPOSITION_PASS) == MOTCHI_RT_DISPOSITION_PASS);
    test.finish();
}

void samples() {
    Fixture test;
    test.start();
    test.ready();
    CHECK(test.session.frame(10, 16'666'667) == MOTCHI_RT_OK);
    CHECK(test.session.surface(facts()) == MOTCHI_RT_OK);
    CHECK(test.session.frame(20, 16'666'667) == MOTCHI_RT_OK);
    CHECK(test.runtime.samples[0].frame_index == 1 && test.runtime.samples[1].frame_index == 2);
    motchi::app::FpsSampler sampler;
    CHECK(!sampler.read(10).visible);
    sampler.setSource(motchi::app::SampleSource::Synthetic);
    CHECK(sampler.offer(test.runtime.samples[0], 10) == motchi::app::SampleVerdict::Coalesced);
    CHECK(sampler.offer(test.runtime.samples[0], 11) == motchi::app::SampleVerdict::Dropped);
    auto measured = test.runtime.samples[1];
    for (uint64_t index = 2; index <= 15; ++index) {
        measured.frame_index = index;
        measured.timestamp_ns += measured.interval_ns;
        CHECK(sampler.offer(measured, measured.timestamp_ns) == (index == 15 ?
              motchi::app::SampleVerdict::Published : motchi::app::SampleVerdict::Coalesced));
    }
    CHECK(sampler.read(measured.timestamp_ns).fps == 60 && sampler.read(measured.timestamp_ns).synthetic);
    CHECK(!sampler.read(2 * motchi::app::FpsSampler::kStaleNs).visible);
    motchi::app::FpsSampler real;
    real.setSource(motchi::app::SampleSource::Real);
    CHECK(real.offer(test.runtime.samples[1], 20) == motchi::app::SampleVerdict::Rejected);
    test.finish();
    test.start();
    test.ready();
    CHECK(test.session.frame(30, 16'666'667) == MOTCHI_RT_OK);
    CHECK(test.runtime.samples[2].frame_index == 1);
    test.finish();
}

// The ledger belongs to the host input stream, so a consumed make's break still
// matches after the runtime stops and restarts.
void pairingSurvivesRestart() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    auto& session = test.session;
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 1)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    test.finish();
    test.start();
    test.ready();
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 0)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    test.finish();
}

// Input dropped during native capture acquisition still schedules CANCEL, which
// releases the capture on the next pump.
void droppedAcquireCancels(uint16_t kind, uint32_t code, int32_t value) {
    Fixture test;
    test.start();
    test.ready();
    test.window.acquireInput = true;
    test.window.acquireKind = kind;
    test.window.acquireCode = code;
    test.window.acquireValue = value;
    test.capture();
    test.window.acquireInput = false;
    const auto cancels = test.runtime.cancels;
    const auto restores = test.window.restores;
    test.session.pump();
    CHECK(test.runtime.cancels == cancels + 1 && test.window.restores == restores + 1);
    test.finish();
}

// A fresh make dropped by a re-entrant operation supersedes the stale consumed slot.
void droppedMakeSupersedes() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    auto& session = test.session;
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 1)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    test.window.nestedBreak = true;
    test.window.nestedCode = 0x1e;
    test.window.nestedValue = 1;
    test.window.nestedDisposition = MOTCHI_RT_DISPOSITION_DROPPED;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    test.window.nestedBreak = false;
    test.window.nestedValue = 0;
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    // The host swallowed the dropped make, so its break is swallowed too.
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 0)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    test.finish();
}

// Alt+F4 is passed to the system outside the runtime after a consumed F4 make lost its release.
void bypassMakeSupersedes() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    auto& session = test.session;
    const auto f4 = event(MOTCHI_RT_INPUT_KEY, 0x3e, 1);
    CHECK(session.input(f4) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    session.supersede(f4);
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x3e, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    test.finish();
}

// A repeat dropped by a re-entrant operation follows its make: swallowed when the
// make was suppressed, passed when the make was passed to the game.
void reentrantRepeatFollowsMake() {
    Fixture test;
    test.start();
    test.ready();
    auto& session = test.session;
    test.capture();
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 1)) == MOTCHI_RT_DISPOSITION_CONSUMED);
    test.window.nestedBreak = true;
    test.window.nestedCode = 0x1e;
    test.window.nestedValue = 2;
    test.window.nestedDisposition = MOTCHI_RT_DISPOSITION_CONSUMED;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    test.window.nestedBreak = false;
    test.window.nestedValue = 0;
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 1)) == MOTCHI_RT_DISPOSITION_PASS);
    test.capture();
    test.window.nestedBreak = true;
    test.window.nestedCode = 0x1e;
    test.window.nestedValue = 2;
    test.window.nestedDisposition = MOTCHI_RT_DISPOSITION_PASS;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    test.window.nestedBreak = false;
    test.window.nestedValue = 0;
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, 0x1e, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    // A repeat whose make was never recorded must not reach the game on its own.
    test.capture();
    test.window.nestedBreak = true;
    test.window.nestedCode = 0x2c;
    test.window.nestedValue = 2;
    test.window.nestedDisposition = MOTCHI_RT_DISPOSITION_DROPPED;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    test.window.nestedBreak = false;
    test.window.nestedValue = 0;
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    test.finish();
}

// Every key code the runtime accepts has a ledger slot, not only set-1 scan codes.
void unslottedKeyCodesPair() {
    motchi::host::InputPairs pairs;
    CHECK(pairs.route(event(MOTCHI_RT_INPUT_KEY, 0xf1, 1), MOTCHI_RT_DISPOSITION_CONSUMED) ==
          MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(pairs.route(event(MOTCHI_RT_INPUT_KEY, 0xf1, 0), MOTCHI_RT_DISPOSITION_PASS) ==
          MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(pairs.route(event(MOTCHI_RT_INPUT_KEY, 0xf1, 0), MOTCHI_RT_DISPOSITION_PASS) ==
          MOTCHI_RT_DISPOSITION_PASS);
}

void reviewPairing() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    auto& session = test.session;
    const auto held = event(MOTCHI_RT_INPUT_KEY, 0xe01d, 1);
    CHECK(session.input(held) == MOTCHI_RT_DISPOSITION_CONSUMED);
    test.window.nestedBreak = true;
    const auto captured = test.runtime.epoch;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    CHECK(test.runtime.breaks == 1 && test.runtime.breakEpoch == captured);
    CHECK(test.runtime.epoch != captured);
    test.window.nestedBreak = false;
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    test.capture();
    CHECK(session.input(held) == MOTCHI_RT_DISPOSITION_CONSUMED);
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    // The previous release went to another application.
    CHECK(session.input(held) == MOTCHI_RT_DISPOSITION_PASS);
    CHECK(session.input(event(MOTCHI_RT_INPUT_KEY, held.code, 0)) == MOTCHI_RT_DISPOSITION_PASS);
    // A break of a make passed to the game, deferred across the capture ack, still reaches the game.
    CHECK(session.input(held) == MOTCHI_RT_DISPOSITION_PASS);
    test.capture();
    const auto breaksBefore = test.runtime.breaks;
    test.window.nestedBreak = true;
    test.window.nestedCode = held.code;
    test.window.nestedDisposition = MOTCHI_RT_DISPOSITION_PASS;
    CHECK(session.surface(facts(false)) == MOTCHI_RT_OK);
    test.window.nestedBreak = false;
    CHECK(test.runtime.breaks == breaksBefore + 1 && test.runtime.breakEpoch != 0);
    CHECK(session.surface(facts()) == MOTCHI_RT_OK);
    test.finish();
    pairingSurvivesRestart();
    reentrantRepeatFollowsMake();
    unslottedKeyCodesPair();
    droppedAcquireCancels(MOTCHI_RT_INPUT_KEY, 0x1e, 1);
    droppedAcquireCancels(MOTCHI_RT_INPUT_WHEEL, 0, 1);
    droppedMakeSupersedes();
    bypassMakeSupersedes();
}

void reviewRelease() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    motchi::host::CaptureRelease release;
    const auto epoch = test.runtime.epoch;
    const auto frameSurface = test.runtime.surface;
    CHECK(test.session.surface(facts()) == MOTCHI_RT_OK);
    CHECK(frameSurface != test.runtime.surface);
    CHECK(motchi::host::CaptureRelease::eligible(epoch, epoch, frameSurface, test.runtime.surface,
          MOTCHI_RT_CAPTURE_INTENT_RELEASE));
    CHECK(!motchi::host::CaptureRelease::eligible(epoch, epoch, frameSurface, test.runtime.surface,
           MOTCHI_RT_CAPTURE_INTENT_ACQUIRE));
    release.request(epoch);
    CHECK(release.pending(epoch));
    CHECK(release.pending(epoch));  // Lost publication leaves the release due.
    test.runtime.intent(MOTCHI_RT_CAPTURE_INTENT_RELEASE, epoch);
    test.session.pump();
    CHECK(test.window.restores == 1 && test.runtime.epoch != epoch);
    release.endEpoch();
    CHECK(!release.pending(epoch));
    test.finish();
}

void reviewOverflow() {
    Fixture test;
    test.start();
    test.ready();
    test.capture();
    motchi::host::CaptureRelease release;
    motchi::host::InputBuffer inbox;
    const auto overflowEpoch = test.runtime.epoch;
    CHECK(!release.resynchronizeFull(overflowEpoch, inbox));
    for (size_t i = 0; i < MOTCHI_RT_MAX_INPUT_BATCH; ++i)
        CHECK(inbox.push(event(MOTCHI_RT_INPUT_MOUSE_MOVE)));
    CHECK(release.resynchronizeFull(overflowEpoch, inbox));
    CHECK(inbox.cancelled() && inbox.events().empty() && release.pending(overflowEpoch));
    test.runtime.intent(MOTCHI_RT_CAPTURE_INTENT_RELEASE, overflowEpoch);
    test.session.pump();
    CHECK(test.window.restores == 1);
    test.finish();
}

struct DesktopPlatform final : motchi::host::DesktopPlatform {
    HWND foreground() noexcept override { return active; }
    HWND captured() noexcept override { return lease; }
    void capture(HWND hwnd) noexcept override { lease = hwnd; }
    void release() noexcept override { lease = nullptr; ++restores; }
    HCURSOR cursor(HCURSOR value) noexcept override { return std::exchange(current, value); }
    HWND active = nullptr;
    HWND lease = nullptr;
    HCURSOR current = LoadCursorW(nullptr, IDC_CROSS);
    unsigned restores = 0;
};

void reviewWindow() {
    Runtime runtime;
    Runtime::current = &runtime;
    runtime.escapeCloses = true;
    DesktopPlatform platform;
    const HCURSOR original = platform.current;
    CHECK(original != nullptr);
    motchi::host::Desktop desktop(Runtime::api, platform);
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = module;
    wc.lpszClassName = L"MotchiHostMessageReplay";
    wc.lpfnWndProc = motchi::host::Desktop::procedure;
    CHECK(RegisterClassW(&wc) != 0);
    const HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"",
        WS_POPUP, -10000, -10000, 300, 200, nullptr, nullptr, module, &desktop);
    CHECK(hwnd != nullptr && desktop.window == hwnd);
    const HWND otherHwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
        WS_POPUP, -9000, -9000, 100, 100, nullptr, nullptr, module, nullptr);
    CHECK(otherHwnd != nullptr);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    platform.active = hwnd;
    CHECK(desktop.session.start(reinterpret_cast<uintptr_t>(hwnd), "C:\\MotchiTest", 100) == MOTCHI_RT_PENDING);
    desktop.started = true;
    const auto tick = [hwnd] { SendMessageW(hwnd, motchi::host::kHostWake, 0, 0); };
    runtime.ready(MOTCHI_RT_OK);
    tick();
    CHECK(runtime.surface > 0);
    runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, runtime.epoch);
    tick();
    CHECK(platform.lease == hwnd && platform.current != original);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0x00010001);
    SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, static_cast<LPARAM>(0xc0010001u));
    tick();
    CHECK(runtime.escapeMakes == 1 && runtime.breaks == 1 && platform.restores == 1);
    CHECK(platform.lease == nullptr && platform.current == original);
    runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, runtime.epoch);
    tick();
    CHECK(platform.lease == hwnd);
    // A client-area make consumed while captured; its release happens in the non-client area.
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    platform.active = nullptr;
    SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
    tick();
    CHECK(platform.lease == nullptr && platform.restores == 2 && runtime.cancels == 1);
    // CE-10 through the non-client path: the consumed make's release reaches the runtime and is swallowed.
    const auto mouseBreaks = runtime.mouseBreaks;
    // The window sits at (-10000, -10000), 300x200; the release is at its centre in screen coordinates.
    SendMessageW(hwnd, WM_NCLBUTTONUP, HTCAPTION,
                 MAKELPARAM(static_cast<WORD>(-9850), static_cast<WORD>(-9900)));
    CHECK(runtime.mouseBreaks == mouseBreaks + 1);
    CHECK(runtime.mouseBreakX == 0.5f && runtime.mouseBreakY == 0.5f);

    // Reacquire in the synthetic host, then model another window taking capture.
    platform.current = original;
    platform.active = hwnd;
    SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
    tick();
    runtime.intent(MOTCHI_RT_CAPTURE_INTENT_ACQUIRE, runtime.epoch);
    tick();
    CHECK(platform.lease == hwnd && desktop.cursorLease && platform.current != original);
    SendMessageW(hwnd, WM_CHAR, 0xd83d, 0x00010001);
    CHECK(desktop.surrogate == 0xd83d);
    const auto cancelsBeforeCaptureLoss = runtime.cancels;
    const auto releasesBeforeCaptureLoss = platform.restores;
    platform.lease = otherHwnd;
    CHECK(platform.active == hwnd);
    SendMessageW(hwnd, WM_CAPTURECHANGED, 0, reinterpret_cast<LPARAM>(otherHwnd));
    CHECK(desktop.surrogate == 0);
    tick();
    CHECK(runtime.cancels == cancelsBeforeCaptureLoss + 1);
    CHECK(!desktop.cursorLease && desktop.previousCursor == nullptr);
    CHECK(platform.current == original);
    CHECK(platform.lease == otherHwnd && platform.restores == releasesBeforeCaptureLoss);
    platform.active = nullptr;
    SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
    tick();
    CHECK(DestroyWindow(otherHwnd));

    CHECK(desktop.timerInterval == 0);
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    tick();
    CHECK(desktop.timerInterval == 50);
    runtime.stopResult = MOTCHI_RT_OK;
    tick();
    CHECK(!desktop.window && runtime.destroys == 1);
    CHECK(UnregisterClassW(wc.lpszClassName, module));
}

void reviewCheckpoint(const char* directory) {
    const auto path = std::filesystem::path(directory) /
        ("cp-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(motchi::core::Clock::ticks()));
    auto root = motchi::config::ScopedRoot::make(path);
    CHECK(root.has_value());
    {
        auto worker = motchi::app::PersistenceWorker::start();
        auto mailbox = std::make_shared<motchi::app::Mailbox>();
        motchi::app::ConfigStore store(std::move(*root), worker, mailbox);
        motchi::UniqueHandle entered(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        motchi::UniqueHandle unblock(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        CHECK(worker && entered && unblock && store.writable());
        CHECK(worker->submit([&] {
            SetEvent(entered.get());
            CHECK(WaitForSingleObject(unblock.get(), 4000) == WAIT_OBJECT_0);
        }));
        CHECK(WaitForSingleObject(entered.get(), 4000) == WAIT_OBJECT_0);
        for (size_t i = 0; i < motchi::app::PersistenceWorker::kMaxQueued; ++i)
            CHECK(worker->submit([] {}));
        motchi::host::SettingsCheckpoint checkpoint;
        auto snapshot = motchi::json::Value::object();
        snapshot.set("version", 1).set("marker", "latest");
        checkpoint.submit(store, snapshot);
        CHECK(store.status() == motchi::app::StoreStatus::WorkerUnavailable);
        mailbox->drain();
        CHECK(checkpoint.pending());
        mailbox->close();
        SetEvent(unblock.get());
        CHECK(worker->stop(4000));
        CHECK(!std::filesystem::exists(store.root().configFile()));
        CHECK(checkpoint.flush(store) && !checkpoint.pending());
        std::string bytes;
        CHECK(motchi::config::defaultFileSystem()->readFile(store.root().configFile(), 4096, bytes, false).ok());
        CHECK(bytes == motchi::json::write(snapshot));
    }
    CHECK(std::filesystem::remove_all(path) > 0);
}

void reviewWorkerStopOutcome() {
    auto worker = motchi::app::PersistenceWorker::start();
    motchi::UniqueHandle entered(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    motchi::UniqueHandle unblock(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    auto callbackBacking = std::make_shared<int>(17);
    std::weak_ptr<int> callbackLifetime = callbackBacking;
    CHECK(worker && entered && unblock);
    CHECK(worker->submit([enteredEvent = entered.get(), unblockEvent = unblock.get(), callbackBacking] {
        SetEvent(enteredEvent);
        CHECK(WaitForSingleObject(unblockEvent, 4000) == WAIT_OBJECT_0);
        CHECK(*callbackBacking == 17);
    }));
    callbackBacking.reset();
    CHECK(WaitForSingleObject(entered.get(), 4000) == WAIT_OBJECT_0);

    CHECK(worker->stopWithOutcome(10) == motchi::app::PersistenceWorker::StopOutcome::TimedOut);
    CHECK(worker->cancellationRequested());
    CHECK(!worker->accepting());
    CHECK(!callbackLifetime.expired());  // The accepted worker job retains its callback backing while active.

    SetEvent(unblock.get());
    CHECK(worker->stopWithOutcome(4000) == motchi::app::PersistenceWorker::StopOutcome::Stopped);
    CHECK(callbackLifetime.expired());  // The completed job is released before stopWithOutcome returns.
    CHECK(worker->stopWithOutcome(10) == motchi::app::PersistenceWorker::StopOutcome::Stopped);
    CHECK(worker->executed() == 1);
    worker.reset();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "review-checkpoint") {
        reviewCheckpoint(argv[2]);
        std::puts("PASS review-checkpoint");
        return 0;
    }
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    if (name == "lifecycle") lifecycle();
    else if (name == "readiness") readiness();
    else if (name == "reentrancy") reentrancy();
    else if (name == "quarantine") quarantine();
    else if (name == "input") input();
    else if (name == "samples") samples();
    else if (name == "review-pairing") reviewPairing();
    else if (name == "review-release") reviewRelease();
    else if (name == "review-overflow") reviewOverflow();
    else if (name == "review-window") reviewWindow();
    else if (name == "review-worker-stop") reviewWorkerStopOutcome();
    else return 2;
    std::printf("PASS %s\n", argv[1]);
    return 0;
}
