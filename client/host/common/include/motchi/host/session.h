// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "motchi/runtime_v1.h"

namespace motchi::host {

// A fresh make replaces the slot. The disposition of a make owns its repeats and
// its break across capture epochs (CE-10); a break clears the slot.
class InputPairs {
public:
    uint8_t route(const motchi_rt_input_event& event, uint8_t proposed) noexcept;
    // True while a make of this slot is recorded and its break has not arrived.
    [[nodiscard]] bool recorded(size_t slot) const noexcept { return owners_[slot].recorded; }
    // One slot per set-1 scan code (plain and 0xE0-prefixed), then the mouse buttons.
    static constexpr size_t kKeySlots = 512;
    static constexpr size_t kSlots = kKeySlots + MOTCHI_RT_MAX_MOUSE_BUTTON;
    static size_t slot(const motchi_rt_input_event& event) noexcept;

private:
    struct Owner {
        bool recorded = false;
        bool suppressed = false;
    };
    std::array<Owner, kSlots> owners_{};
};

// Owner synchronizes access. Surface generation gates acquire only.
class InputBuffer;

class CaptureRelease {
public:
    static bool eligible(uint32_t requestedEpoch, uint32_t currentEpoch, uint64_t requestedSurface,
                         uint64_t currentSurface, uint32_t intent) noexcept;
    void request(uint32_t epoch) noexcept { epoch_ = epoch; }
    void endEpoch() noexcept { epoch_.reset(); }
    [[nodiscard]] bool pending(uint32_t epoch) const noexcept { return epoch_ == epoch; }
    bool resynchronizeFull(uint32_t epoch, InputBuffer& inbox) noexcept;

private:
    std::optional<uint32_t> epoch_;
};

// A full inbox is replaced with a resynchronization boundary. The dispatch
// ledger lives separately so a lost UI event cannot orphan a host release.
class InputBuffer {
public:
    bool push(const motchi_rt_input_event& event) noexcept;
    void cancel() noexcept;
    [[nodiscard]] std::span<const motchi_rt_input_event> events() const noexcept {
        return {events_.data(), count_};
    }
    [[nodiscard]] bool cancelled() const noexcept { return cancelled_; }
    [[nodiscard]] bool full() const noexcept { return count_ == events_.size(); }

private:
    std::array<motchi_rt_input_event, MOTCHI_RT_MAX_INPUT_BATCH> events_{};
    size_t count_ = 0;
    bool cancelled_ = false;
};

// Dispatch-thread lease and window operations. Implementations may pump messages.
class WindowPort {
public:
    virtual ~WindowPort() = default;
    virtual bool acquireCapture() noexcept = 0;
    virtual void restoreCapture() noexcept = 0;
    virtual void closeWindow() noexcept = 0;
    virtual void wakeDispatch() noexcept {}
};

class Session {
public:
    // Keep the session and window port alive, including after a stop timeout,
    // until pump() finishes destruction and closes the owned window.
    Session(const motchi_rt_api_v1& api, WindowPort& window) noexcept;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    motchi_rt_status start(uint64_t handle, std::string_view root, uint32_t readyTimeoutMs);
    motchi_rt_status surface(motchi_rt_surface_info facts);
    motchi_rt_status frame(uint64_t nowNs, uint64_t syntheticIntervalNs = 0);
    motchi_rt_status sample(uint64_t nowNs, uint64_t syntheticIntervalNs);
    uint8_t input(motchi_rt_input_event event);
    // Records a fresh make that the host applies without the runtime (e.g. a
    // native shortcut passed to the system), so it supersedes any stale slot.
    void supersede(motchi_rt_input_event event) noexcept;
    void cancel();
    void close();
    void pump();

    [[nodiscard]] motchi_rt_status result() const noexcept { return result_; }
    [[nodiscard]] uint32_t state() const noexcept { return state_; }
    [[nodiscard]] uint64_t runtimeGeneration() const noexcept { return generation_; }

private:
    static void MOTCHI_RT_CALL readiness(void*, uint64_t, motchi_rt_status) noexcept;
    static void MOTCHI_RT_CALL captureIntent(void*, uint32_t, uint32_t) noexcept;
    void applyCapture(bool acquire, bool acknowledge);
    void beginStop(uint32_t reason);
    uint8_t send(motchi_rt_input_event event);
    void flushBreaks();
    void leaveDispatch();
    motchi_rt_status submitSample(uint64_t nowNs, uint64_t intervalNs);

    const motchi_rt_api_v1& api_;
    WindowPort& window_;
    const motchi_rt_host_v1 callbacks_;
    motchi_rt_instance* instance_ = nullptr;
    std::atomic<uint64_t> liveGeneration_{0};
    std::atomic<motchi_rt_status> ready_{MOTCHI_RT_PENDING};
    std::atomic<uint64_t> intent_{0};
    uint64_t generation_ = 0;
    uint64_t surfaceGeneration_ = 0;
    uint64_t frameIndex_ = 0;
    uint32_t epoch_ = 0;
    uint32_t state_ = MOTCHI_RT_STATE_STOPPED;
    uint32_t depth_ = 0;
    motchi_rt_status result_ = MOTCHI_RT_OK;
    InputPairs pairs_;
    std::array<std::optional<motchi_rt_input_event>, InputPairs::kSlots> deferredBreaks_{};
    bool haveDeferredBreaks_ = false;
    bool focused_ = false;
    bool captured_ = false;
    bool closePending_ = false;
    bool cancelPending_ = false;
    bool windowOpen_ = false;
};

}  // namespace motchi::host
