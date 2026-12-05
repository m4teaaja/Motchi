// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/host/session.h"

#include <exception>
#include <utility>

#include "motchi/core/scope_exit.h"
#include "motchi/runtime_v1_reference.h"

namespace motchi::host {

size_t InputPairs::slot(const motchi_rt_input_event& event) noexcept {
    // Set-1 scan codes as RUNTIME_V1 defines them: one byte, optionally 0xE0-prefixed.
    if (event.kind == MOTCHI_RT_INPUT_KEY && event.code) {
        if (event.code <= 0xffu) return event.code;
        if ((event.code & 0xffffff00u) == 0xe000u) return 256u + (event.code & 0xffu);
    }
    if (event.kind == MOTCHI_RT_INPUT_MOUSE_BUTTON && event.code >= 1 && event.code <= MOTCHI_RT_MAX_MOUSE_BUTTON)
        return kKeySlots + event.code - 1;
    return kSlots;
}

uint8_t InputPairs::route(const motchi_rt_input_event& event, uint8_t proposed) noexcept {
    const size_t index = slot(event);
    if (index == kSlots) return proposed;
    auto& owner = owners_[index];
    if (event.value == 1) {
        // The host suppresses every make that is not PASS (consumed or dropped), so
        // the system never saw it and must not see its break either.
        owner = {true, proposed != MOTCHI_RT_DISPOSITION_PASS};
        return proposed;
    }
    // CE-10: the runtime pairs a consumed make with its break across CANCEL and
    // capture loss, so the break and repeats of a consumed make stay consumed.
    const bool suppressed = owner.suppressed;
    if (event.value == 0) owner = {};
    return suppressed ? MOTCHI_RT_DISPOSITION_CONSUMED : MOTCHI_RT_DISPOSITION_PASS;
}

bool InputBuffer::push(const motchi_rt_input_event& event) noexcept {
    if (count_ == events_.size()) {
        cancel();
        return false;
    }
    events_[count_++] = event;
    return true;
}

void InputBuffer::cancel() noexcept {
    count_ = 0;
    cancelled_ = true;
}

bool CaptureRelease::eligible(uint32_t requestedEpoch, uint32_t currentEpoch, uint64_t requestedSurface,
                              uint64_t currentSurface, uint32_t intent) noexcept {
    return requestedEpoch == currentEpoch &&
           (intent == MOTCHI_RT_CAPTURE_INTENT_RELEASE || requestedSurface == currentSurface);
}

bool CaptureRelease::resynchronizeFull(uint32_t epoch, InputBuffer& inbox) noexcept {
    if (!inbox.full()) return false;
    request(epoch);
    inbox.cancel();
    return true;
}

Session::Session(const motchi_rt_api_v1& api, WindowPort& window) noexcept
    : api_(api), window_(window),
      callbacks_{{sizeof(motchi_rt_host_v1), MOTCHI_RT_ABI_MAJOR, MOTCHI_RT_ABI_MINOR,
                  MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0 | MOTCHI_RT_HOST_CAP_INPUT_EVENTS |
                      MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL | MOTCHI_RT_HOST_CAP_FRAME_SAMPLES,
                  0, 0},
                 this, nullptr, readiness, captureIntent, nullptr} {}

Session::~Session() {
    // The window and callback context must be retained together through quarantine.
    if (instance_) std::terminate();
}

void MOTCHI_RT_CALL Session::readiness(void* context, uint64_t generation, motchi_rt_status status) noexcept {
    auto& self = *static_cast<Session*>(context);
    if (generation == self.liveGeneration_.load()) {
        motchi_rt_status pending = MOTCHI_RT_PENDING;
        if (self.ready_.compare_exchange_strong(pending, status)) self.window_.wakeDispatch();
    }
}

void MOTCHI_RT_CALL Session::captureIntent(void* context, uint32_t epoch, uint32_t intent) noexcept {
    auto& self = *static_cast<Session*>(context);
    if (self.liveGeneration_.load()) {
        self.intent_.store((static_cast<uint64_t>(epoch) << 32) | (intent + 1u));
        self.window_.wakeDispatch();
    }
}

motchi_rt_status Session::start(uint64_t handle, std::string_view root, uint32_t readyTimeoutMs) {
    if (depth_) return MOTCHI_RT_E_REENTRANT;
    if (state_ == MOTCHI_RT_STATE_STOPPING || state_ == MOTCHI_RT_STATE_QUARANTINED) return MOTCHI_RT_E_BUSY;
    if (instance_) return MOTCHI_RT_E_WRONG_STATE;
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    windowOpen_ = true;
    surfaceGeneration_ = 0;
    frameIndex_ = 0;
    epoch_ = 0;
    focused_ = false;
    closePending_ = false;
    cancelPending_ = false;
    // The pairing ledger follows the host input stream, so it survives stop/start.
    ready_.store(MOTCHI_RT_PENDING);
    intent_.store(0);
    const motchi_rt_query_info query{sizeof(query), MOTCHI_RT_PROFILE_STANDALONE_DEV, MOTCHI_RT_PLATFORM_WINDOWS_X64,
                                   0, &callbacks_};
    motchi_rt_query_result queryResult{};
    queryResult.struct_size = sizeof(queryResult);
    result_ = api_.query(&query, &queryResult);
    if (result_ == MOTCHI_RT_OK) {
        if (root.size() > MOTCHI_RT_MAX_DATA_ROOT_BYTES) {
            result_ = MOTCHI_RT_E_SPAN_TOO_LONG;
        } else {
            const motchi_rt_create_info create{sizeof(create), query.profile_id, query.platform_id, 0, &callbacks_,
                                              handle, {root.data(), static_cast<uint32_t>(root.size()), 0}, {}};
            result_ = api_.create(&create, &instance_);
        }
    }
    if (result_ != MOTCHI_RT_OK) {
        beginStop(MOTCHI_RT_STOP_FAILURE);
        return result_;
    }
    liveGeneration_.store(++generation_);
    state_ = MOTCHI_RT_STATE_INITIALIZING;
    const motchi_rt_init_info init{sizeof(init), readyTimeoutMs, generation_};
    const auto status = api_.initialize(instance_, &init);
    if (status != MOTCHI_RT_PENDING) {
        result_ = status;
        beginStop(MOTCHI_RT_STOP_FAILURE);
    }
    return status;
}

motchi_rt_status Session::surface(motchi_rt_surface_info facts) {
    if (depth_) return MOTCHI_RT_E_REENTRANT;
    if (!instance_ || !liveGeneration_.load()) return MOTCHI_RT_E_STOPPING;
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    facts.generation = surfaceGeneration_ + 1;
    const auto status = api_.surface_changed(instance_, &facts);
    if (status == MOTCHI_RT_OK) {
        surfaceGeneration_ = facts.generation;
        const bool wasFocused = focused_;
        focused_ = (facts.flags & (MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE |
                                   MOTCHI_RT_SURFACE_MINIMIZED)) ==
                   (MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE);
        if (wasFocused && !focused_) {
            motchi_rt_input_event event{};
            event.kind = MOTCHI_RT_INPUT_CANCEL;
            event.capture_epoch = epoch_;
            send(event);
            intent_.exchange(0);
            applyCapture(false, true);
        }
    }
    return status;
}

motchi_rt_status Session::frame(uint64_t nowNs, uint64_t syntheticIntervalNs) {
    if (depth_) return MOTCHI_RT_E_REENTRANT;
    if (!instance_ || !liveGeneration_.load()) return MOTCHI_RT_E_STOPPING;
    if (state_ != MOTCHI_RT_STATE_READY && state_ != MOTCHI_RT_STATE_ACTIVE) return MOTCHI_RT_E_WRONG_STATE;
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    if (syntheticIntervalNs) {
        const auto status = submitSample(nowNs, syntheticIntervalNs);
        if (status != MOTCHI_RT_OK && status != MOTCHI_RT_DROPPED) return status;
    }
    const auto status = api_.request_frame(instance_, surfaceGeneration_);
    if (status == MOTCHI_RT_OK) state_ = MOTCHI_RT_STATE_ACTIVE;
    if (status == MOTCHI_RT_E_INTERNAL || status == MOTCHI_RT_E_DEVICE_UNAVAILABLE) {
        result_ = status;
        beginStop(MOTCHI_RT_STOP_FAILURE);
    }
    return status;
}

motchi_rt_status Session::sample(uint64_t nowNs, uint64_t syntheticIntervalNs) {
    if (depth_) return MOTCHI_RT_E_REENTRANT;
    if (!instance_ || !liveGeneration_.load()) return MOTCHI_RT_E_STOPPING;
    if (state_ != MOTCHI_RT_STATE_READY && state_ != MOTCHI_RT_STATE_ACTIVE) return MOTCHI_RT_E_WRONG_STATE;
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    return submitSample(nowNs, syntheticIntervalNs);
}

motchi_rt_status Session::submitSample(uint64_t nowNs, uint64_t intervalNs) {
    const motchi_rt_frame_sample sample{sizeof(sample), MOTCHI_RT_SAMPLE_HAS_TIMESTAMP |
        MOTCHI_RT_SAMPLE_HAS_INTERVAL | MOTCHI_RT_SAMPLE_SYNTHETIC, frameIndex_ + 1, nowNs, intervalNs};
    const auto status = api_.frame_sample(instance_, &sample);
    if (status == MOTCHI_RT_OK || status == MOTCHI_RT_DROPPED) ++frameIndex_;
    if (status == MOTCHI_RT_E_INTERNAL || status == MOTCHI_RT_E_DEVICE_UNAVAILABLE) {
        result_ = status;
        beginStop(MOTCHI_RT_STOP_FAILURE);
    }
    return status;
}

uint8_t Session::send(motchi_rt_input_event event) {
    if (!instance_ || !liveGeneration_.load()) return MOTCHI_RT_DISPOSITION_PASS;
    uint8_t disposition = MOTCHI_RT_DISPOSITION_PASS;
    const motchi_rt_input_batch batch{sizeof(batch), 1, &event, &disposition, 1, epoch_};
    if (api_.input(instance_, &batch) != MOTCHI_RT_OK) return MOTCHI_RT_DISPOSITION_PASS;
    return disposition;
}

uint8_t Session::input(motchi_rt_input_event event) {
    event.capture_epoch = epoch_;
    if (depth_) {
        const size_t slot = InputPairs::slot(event);
        if (event.value == 0 && slot != InputPairs::kSlots) {
            deferredBreaks_[slot] = event;
            haveDeferredBreaks_ = true;
            return pairs_.route(event, MOTCHI_RT_DISPOSITION_PASS);
        }
        cancelPending_ = true;
        // A dropped make supersedes its slot. A repeat follows its make: consumed stays
        // consumed, passed stays passed. A repeat without a recorded make, and input
        // without a slot, is dropped.
        if (slot != InputPairs::kSlots && (event.value == 1 || pairs_.recorded(slot))) return pairs_.route(event, MOTCHI_RT_DISPOSITION_DROPPED);
        return MOTCHI_RT_DISPOSITION_DROPPED;
    }
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    return pairs_.route(event, send(event));
}

void Session::supersede(motchi_rt_input_event event) noexcept {
    if (event.value != 1) return;
    event.capture_epoch = epoch_;
    (void)pairs_.route(event, MOTCHI_RT_DISPOSITION_PASS);
}

void Session::flushBreaks() {
    if (!std::exchange(haveDeferredBreaks_, false)) return;
    for (auto& pending : deferredBreaks_) {
        if (auto event = std::exchange(pending, {})) (void)send(*event);
    }
}

void Session::leaveDispatch() {
    // Native operations may synchronously pump a break. Forward it after the
    // outer call returns, with the production epoch captured at arrival.
    flushBreaks();
    --depth_;
}

void Session::applyCapture(bool acquire, bool acknowledge) {
    if (acquire && focused_ && !closePending_) {
        if (!captured_) captured_ = window_.acquireCapture();
    } else if (captured_) {
        captured_ = false;
        window_.restoreCapture();
    }
    if (acknowledge) {
        flushBreaks();
        const motchi_rt_capture_info info{sizeof(info), ++epoch_,
            captured_ ? MOTCHI_RT_CAPTURE_RUNTIME : MOTCHI_RT_CAPTURE_NONE,
            captured_ ? MOTCHI_RT_CAPTURE_CURSOR_VISIBLE : 0u};
        (void)api_.capture_changed(instance_, &info);
    }
}

void Session::cancel() {
    cancelPending_ = true;
    pump();
}

void Session::beginStop(uint32_t reason) {
    liveGeneration_.store(0);
    if (instance_) {
        state_ = MOTCHI_RT_STATE_STOPPING;
        (void)api_.request_stop(instance_, reason);
    }
    applyCapture(false, false);
    if (!instance_ && std::exchange(windowOpen_, false)) window_.closeWindow();
}

void Session::close() {
    closePending_ = true;
    pump();
}

void Session::pump() {
    if (depth_) return;
    ++depth_;
    ScopeExit leave([this] { leaveDispatch(); });
    if (std::exchange(closePending_, false) && windowOpen_ &&
        state_ != MOTCHI_RT_STATE_STOPPING && state_ != MOTCHI_RT_STATE_QUARANTINED)
        beginStop(MOTCHI_RT_STOP_SURFACE_CLOSING);
    if (!instance_) return;
    if (!liveGeneration_.load()) {
        motchi_rt_stop_status stop{};
        stop.struct_size = sizeof(stop);
        const auto status = api_.poll_stop(instance_, &stop);
        if (status == MOTCHI_RT_E_QUIESCENCE_TIMEOUT) state_ = MOTCHI_RT_STATE_QUARANTINED;
        if (status == MOTCHI_RT_OK && api_.destroy(instance_) == MOTCHI_RT_OK) {
            instance_ = nullptr;
            state_ = MOTCHI_RT_STATE_STOPPED;
            if (std::exchange(windowOpen_, false)) window_.closeWindow();
        }
        return;
    }
    const auto ready = ready_.load();
    if (state_ == MOTCHI_RT_STATE_INITIALIZING && ready != MOTCHI_RT_PENDING) {
        result_ = ready;
        if (ready == MOTCHI_RT_OK) state_ = MOTCHI_RT_STATE_READY;
        else {
            beginStop(MOTCHI_RT_STOP_FAILURE);
            return;
        }
    }
    const uint64_t intent = intent_.exchange(0);
    if (std::exchange(cancelPending_, false)) {
        motchi_rt_input_event event{};
        event.kind = MOTCHI_RT_INPUT_CANCEL;
        event.capture_epoch = epoch_;
        send(event);
        applyCapture(false, true);
    } else if (intent && static_cast<uint32_t>(intent >> 32) == epoch_) {
        applyCapture(static_cast<uint32_t>(intent) == MOTCHI_RT_CAPTURE_INTENT_ACQUIRE + 1u, true);
    }
}

}  // namespace motchi::host
