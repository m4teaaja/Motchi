// Provenance: reference A native/src/overlay/overlay_window.h (SHA-256 51e00fc9e52eebe9834a950240afae78cf5e4161a7fdb0914ab20a0a307ad34a),
// adapted (S02): the window is owned by the approved target window (never a candidate for the process main
// window, kept above its owner without WS_EX_TOPMOST), ignores external WM_CLOSE (02G defect), keeps itself
// hidden while the overlay wants it hidden, and needs no process-global instance pointer. Size, DPI and focus
// come from the host's Runtime V1 surface snapshot; only the client origin is read from the target.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <cstdint>

#include "motchi/platform/win32.h"

namespace motchi::log {
class Log;
}

namespace motchi::overlay {

// Click-through, non-activating popup owned by the target window, presenting DirectComposition content.
// Every method runs on the thread that created it (the overlay render thread), which pumps its messages.
// While visible, the overlay tracks target-process location and destroy events. Normal window messages
// can still wake the owner while waiting. No display affinity is set: normal capture visibility.
class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow() { destroy(); }
    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    bool create(HWND target, log::Log* log);
    void destroy();

    [[nodiscard]] HWND hwnd() const { return hwnd_; }
    [[nodiscard]] HWND target() const { return target_; }
    [[nodiscard]] bool targetAlive() const;
    // Screen position (physical pixels) of the target's client-area origin.
    [[nodiscard]] bool clientOrigin(POINT& out) const;

    // Returns true when the requested transition completed, including successful OS deregistration.
    bool setTracking(bool on);
    // True while any tracking hook is installed. The location and destroy hooks are installed as a pair, but
    // a partial registration (location failed, destroy succeeded) still counts as tracking so that disable
    // clears the surviving handle and the thread-local route.
    [[nodiscard]] bool tracking() const { return hooks_[0] != nullptr || hooks_[1] != nullptr; }
    // True once after the target moved, the display or DPI changed, or the target was destroyed.
    bool takeTargetChanged();

    // Test-only seam (internal header, not a cross-session contract): direct access to the two WinEvent hook
    // slots, for the partial-registration regression test. It reproduces "location hook failed, destroy hook
    // succeeded" and asserts that disable clears the surviving handle and render-thread route. Product code
    // never calls these.
    [[nodiscard]] HWINEVENTHOOK hookSlot(int index) const { return hooks_[index]; }
    bool clearHookSlot(int index) {
        if (hooks_[index]) {
            if (!UnhookWinEvent(hooks_[index])) return false;
            hooks_[index] = nullptr;
        }
        return true;
    }
    [[nodiscard]] bool trackedForTest() const;

    // Shows the window at `rect` (screen px) without activating it.
    void place(const RECT& rect);
    void hide();
    [[nodiscard]] bool shown() const { return shown_; }
    [[nodiscard]] const RECT& placement() const { return placed_; }

    // Diagnostics: external close requests ignored, show attempts suppressed while hidden, and whether the
    // window was destroyed by someone else (e.g. its owner was destroyed before stop: a host contract breach).
    [[nodiscard]] uint64_t closeRequestsIgnored() const { return closeIgnored_; }
    [[nodiscard]] uint64_t showsSuppressed() const { return showsSuppressed_; }
    [[nodiscard]] bool destroyedExternally() const { return lost_; }

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK winEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    HWND hwnd_ = nullptr;
    HWND target_ = nullptr;
    DWORD targetPid_ = 0;
    HWINEVENTHOOK hooks_[2] = {};
    log::Log* log_ = nullptr;
    bool changed_ = true;
    bool shown_ = false;
    bool wantShown_ = false;
    bool destroying_ = false;
    bool lost_ = false;
    bool targetGone_ = false;
    RECT placed_{};
    uint64_t closeIgnored_ = 0;
    uint64_t showsSuppressed_ = 0;
};

}  // namespace motchi::overlay
