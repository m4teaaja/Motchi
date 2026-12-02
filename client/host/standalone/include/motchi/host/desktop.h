// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <optional>
#include <utility>
#include "motchi/host/session.h"
#include "motchi/host/startup_handshake.h"
#include "motchi/platform/clock.h"

namespace motchi::host {

inline constexpr UINT_PTR kHostTimer = 1;
inline constexpr UINT kHostWake = WM_APP + 1;
inline constexpr uint64_t kSampleInterval = 16'666'667;

// Native input ownership operations. The desktop decides when it is safe to
// call them, and translation is independent of these platform operations.
class DesktopPlatform {
public:
    virtual ~DesktopPlatform() = default;
    virtual HWND foreground() noexcept = 0;
    virtual HWND captured() noexcept = 0;
    virtual void capture(HWND window) noexcept = 0;
    virtual void release() noexcept = 0;
    virtual HCURSOR cursor(HCURSOR value) noexcept = 0;
};

DesktopPlatform& nativeDesktopPlatform() noexcept;
using core::Clock;

struct Desktop final : motchi::host::WindowPort {
    explicit Desktop(const motchi_rt_api_v1& api, DesktopPlatform& platformPort = nativeDesktopPlatform(),
                     std::optional<StartupLaunchContext> startup = {}, HANDLE readinessPipe = nullptr)
        : platform(platformPort), session(api, *this), startup(std::move(startup)), readinessPipe(readinessPipe) {}

    bool acquireCapture() noexcept override {
        if (platform.foreground() != window || platform.captured()) return false;
        platform.capture(window);
        if (platform.captured() != window) return false;
        previousCursor = platform.cursor(LoadCursorW(nullptr, IDC_ARROW));
        cursorLease = true;
        return true;
    }

    void restoreCapture() noexcept override {
        if (!cursorLease) return;
        cursorLease = false;
        if (platform.captured() == window) platform.release();
        if (platform.foreground() == window) platform.cursor(previousCursor);
        previousCursor = nullptr;
    }

    void closeWindow() noexcept override {
        reportStartupFailure(MOTCHI_RT_E_STOPPING);
        if (window) {
            KillTimer(window, kHostTimer);
            DestroyWindow(window);
        }
    }

    void surface() {
        if (!started || !window) return;
        RECT rect{};
        POINT origin{};
        if (!GetClientRect(window, &rect) || !ClientToScreen(window, &origin)) return;
        uint32_t flags = 0;
        const bool minimized = IsIconic(window) || rect.right <= 0 || rect.bottom <= 0;
        if (minimized) flags |= MOTCHI_RT_SURFACE_MINIMIZED;
        if (IsWindowVisible(window)) flags |= MOTCHI_RT_SURFACE_VISIBLE;
        const bool focused = platform.foreground() == window;
        if (focused) flags |= MOTCHI_RT_SURFACE_FOCUSED;
        if (!focused || minimized) surrogate = 0;
        const UINT dpi = GetDpiForWindow(window);
        const motchi_rt_surface_info facts{sizeof(facts), flags, reinterpret_cast<uintptr_t>(window), 0,
            minimized ? 0u : static_cast<uint32_t>(rect.right),
            minimized ? 0u : static_cast<uint32_t>(rect.bottom), 0, 0, dpi, dpi};
        if (facts.flags == previousSurface.flags && facts.client_width == previousSurface.client_width &&
            facts.client_height == previousSurface.client_height && facts.dpi_x == previousSurface.dpi_x &&
            origin.x == previousOrigin.x && origin.y == previousOrigin.y) return;
        const auto status = session.surface(facts);
        if (status == MOTCHI_RT_E_REENTRANT) {
            surfacePending = true;
            wakeDispatch();
        } else if (status == MOTCHI_RT_OK) {
            previousSurface = facts;
            previousOrigin = origin;
            needsFrame = true;
        }
    }

    void tick() {
        if (std::exchange(surfacePending, false)) surface();
        session.pump();
        if (startup && !startupNoticeSent) {
            if (session.state() == MOTCHI_RT_STATE_READY || session.state() == MOTCHI_RT_STATE_ACTIVE) {
                startupNoticeSent = writeStartupReadyNotice(readinessPipe, *startup, GetCurrentProcessId(),
                    static_cast<uint32_t>(session.runtimeGeneration()), MOTCHI_RT_OK);
                if (!startupNoticeSent) session.close();
            } else if (session.state() == MOTCHI_RT_STATE_STOPPED) {
                reportStartupFailure(session.result());
            }
        }
        if (!window) return;
        const auto state = session.state();
        const wchar_t* title = L"Motchi Standalone Dev";
        if (state == MOTCHI_RT_STATE_INITIALIZING) title = L"Motchi Standalone Dev — Starting";
        if (state == MOTCHI_RT_STATE_STOPPING) title = L"Motchi Standalone Dev — Closing";
        if (state == MOTCHI_RT_STATE_QUARANTINED) title = L"Motchi Standalone Dev — Waiting for runtime to stop";
        if (state != lastTitleState && !(lastTitleState == MOTCHI_RT_STATE_READY && state == MOTCHI_RT_STATE_ACTIVE)) {
            SetWindowTextW(window, title);
            lastTitleState = state;
        }
        if (state == MOTCHI_RT_STATE_READY || state == MOTCHI_RT_STATE_ACTIVE) {
            if (needsFrame && session.frame(Clock::nanoseconds()) == MOTCHI_RT_OK) needsFrame = false;
            if (platform.foreground() == window) (void)session.sample(Clock::nanoseconds(), kSampleInterval);
        }
        if (!window) return;
        const auto current = session.state();
        const bool stopping = current == MOTCHI_RT_STATE_STOPPING || current == MOTCHI_RT_STATE_QUARANTINED;
        const bool sampling = (current == MOTCHI_RT_STATE_READY || current == MOTCHI_RT_STATE_ACTIVE) &&
                              platform.foreground() == window;
        const UINT interval = stopping ? 50u : sampling ? 16u : 0u;
        if (timerInterval != interval) {
            KillTimer(window, kHostTimer);
            timerInterval = interval && SetTimer(window, kHostTimer, interval, nullptr) ? interval : 0u;
            if (interval && !timerInterval) wakeDispatch();
        }
    }

    void wakeDispatch() noexcept override { PostMessageW(window, kHostWake, 0, 0); }

    bool event(UINT message, WPARAM wparam, LPARAM lparam);
    void reportStartupFailure(motchi_rt_status status) noexcept {
        if (!startup || startupNoticeSent) return;
        startupNoticeSent = writeStartupReadyNotice(readinessPipe, *startup, GetCurrentProcessId(), 0, status);
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

    DesktopPlatform& platform;
    HWND window = nullptr;
    HCURSOR previousCursor = nullptr;
    motchi::host::Session session;
    std::optional<StartupLaunchContext> startup;
    HANDLE readinessPipe = nullptr;
    uint32_t lastTitleState = 0;
    uint16_t surrogate = 0;
    bool cursorLease = false;
    bool started = false;
    bool startupNoticeSent = false;
    bool needsFrame = true;
    bool surfacePending = false;
    UINT timerInterval = 0;
    motchi_rt_surface_info previousSurface{};
    POINT previousOrigin{};
};

}  // namespace motchi::host
